/**
 * SPDX-FileComment: CLI entry point for the Reverse Geocoding application.
 * SPDX-FileType: SOURCE
 * SPDX-FileContributor: ZHENG Robert
 * SPDX-FileCopyrightText: 2026 ZHENG Robert
 * SPDX-License-Identifier: MIT
 *
 * @file reverse_geo_optimized.cpp
 * @brief Vollständig optimierte, parallelisierte und lauffähige Version.
 * @version 0.4.0
 * @date 2026-03-31
 *
 * Änderungen / Ziele:
 *  - Vollständig lauffähiger C++23-Quelltext (eine Datei)
 *  - Parallelisierte Ordnerverarbeitung (std::execution::par)
 *  - Asynchrone Überlappung von Netzwerk-Latenz mittels std::async
 *  - LRU-Cache für Reverse-Geocoding-Ergebnisse
 *  - Robuste EXIF/GPS-Parsing- und XMP/EXIF/IPTC-Schreiblogik (Exiv2)
 *  - Optionaler --folder / --rekursive Modus
 *  - Optionaler --copyright Parameter (überschreibt vorhandene Werte)
 *
 * Hinweise:
 *  - Benötigt Exiv2-Dev (Header + lib) und nlohmann/json sowie CLI11.
 *  - Linker: -lexiv2
 *
 * Kompilieren (Beispiel):
 *  g++ -std=c++23 reverse_geo_optimized.cpp -o reverse_geo \
 *      -I/path/to/cli11/include -I/path/to/nlohmann -lexiv2 -pthread
 */

#include <CLI/CLI.hpp>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <future>
#include <iostream>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <atomic>
#include <thread>

// std::execution::par needs a PSTL backend. Apple's libc++ does not ship one
// (its <execution> header only declares the policies behind the experimental
// PSTL switch), so the include is optional and parallel_for_each() falls back
// to std::thread.
#if defined(__has_include)
#if __has_include(<execution>)
#include <execution>
#endif
#endif

#include <exiv2/exiv2.hpp>
#include <nlohmann/json.hpp>

#include "regeocode/http_client.hpp"
#include "regeocode/re_geocode_core.hpp"

// Adapter Headers (wie in deiner Codebasis)
#include "regeocode/adapter_bing.hpp"
#include "regeocode/adapter_country.hpp"
#include "regeocode/adapter_country_info.hpp"
#include "regeocode/adapter_geonames_timezone.hpp"
#include "regeocode/adapter_geonames_wikipedia.hpp"
#include "regeocode/adapter_google.hpp"
#include "regeocode/adapter_marea_tides.hpp"
#include "regeocode/adapter_nominatim.hpp"
#include "regeocode/adapter_opencage.hpp"
#include "regeocode/adapter_openweather.hpp"
#include "regeocode/adapter_pollution.hpp"
#include "regeocode/adapter_seaweather.hpp"
#include "regeocode/adapter_tides.hpp"

namespace fs = std::filesystem;

/* ---------------------------
   Hilfsfunktionen / Utilities
   --------------------------- */

static inline std::string default_if_empty(const std::string &s,
                                           const std::string &def) {
  return s.empty() ? def : s;
}

std::vector<std::string> parse_list(const std::string &input) {
  std::vector<std::string> list;
  std::stringstream ss(input);
  std::string segment;
  while (std::getline(ss, segment, ',')) {
    size_t first = segment.find_first_not_of(' ');
    if (first != std::string::npos) {
      size_t last = segment.find_last_not_of(' ');
      list.push_back(segment.substr(first, last - first + 1));
    }
  }
  return list;
}

static double rational_token_to_double(const std::string &token) {
  auto slash = token.find('/');
  if (slash == std::string::npos) {
    return std::stod(token);
  } else {
    double num = std::stod(token.substr(0, slash));
    double den = std::stod(token.substr(slash + 1));
    return den == 0.0 ? 0.0 : num / den;
  }
}

static std::optional<double>
parse_exif_gps_to_decimal(const std::string &value_str,
                          const std::optional<std::string> &ref) {
  if (value_str.empty())
    return std::nullopt;
  std::stringstream ss(value_str);
  std::vector<std::string> parts;
  std::string token;
  while (ss >> token)
    parts.push_back(token);
  if (parts.empty())
    return std::nullopt;

  double deg = rational_token_to_double(parts[0]);
  double min = parts.size() > 1 ? rational_token_to_double(parts[1]) : 0.0;
  double sec = parts.size() > 2 ? rational_token_to_double(parts[2]) : 0.0;

  double decimal = deg + (min / 60.0) + (sec / 3600.0);
  if (ref && !ref->empty()) {
    char c = std::toupper((*ref)[0]);
    if (c == 'S' || c == 'W')
      decimal = -decimal;
  }
  return decimal;
}

static bool is_image_file(const fs::path &p) {
  if (!p.has_extension())
    return false;
  std::string ext = p.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return (ext == ".jpg" || ext == ".jpeg" || ext == ".tif" || ext == ".tiff" ||
          ext == ".png");
}

/* ---------------------------
   LRU Cache für Geocoding
   --------------------------- */

class GeoCache {
public:
  explicit GeoCache(size_t max_size = 1024) : max_size_(max_size) {}

  bool get(const std::string &key, nlohmann::json &out) {
    std::scoped_lock lock(mutex_);
    auto it = map_.find(key);
    if (it == map_.end())
      return false;
    list_.splice(list_.begin(), list_, it->second.second);
    out = it->second.first;
    return true;
  }

  void put(const std::string &key, const nlohmann::json &value) {
    std::scoped_lock lock(mutex_);
    auto it = map_.find(key);
    if (it != map_.end()) {
      it->second.first = value;
      list_.splice(list_.begin(), list_, it->second.second);
      return;
    }
    list_.push_front(key);
    map_[key] = {value, list_.begin()};
    if (map_.size() > max_size_) {
      auto last = list_.back();
      map_.erase(last);
      list_.pop_back();
    }
  }

private:
  size_t max_size_;
  std::list<std::string> list_;
  std::unordered_map<
      std::string, std::pair<nlohmann::json, std::list<std::string>::iterator>>
      map_;
  std::mutex mutex_;
};

static GeoCache GEO_CACHE(1024);

/* ---------------------------
   Async wrapper für Geocoder
   --------------------------- */

static std::string coords_key(double lat, double lon,
                              const std::vector<std::string> &priority,
                              const std::string &lang) {
  std::ostringstream oss;
  oss.setf(std::ios::fixed);
  oss.precision(6);
  oss << lat << "," << lon << "|" << (priority.empty() ? "" : priority.front())
      << "|" << lang;
  return oss.str();
}

static std::shared_future<nlohmann::json>
async_reverse_geocode_cached(regeocode::ReverseGeocoder &geocoder, double lat,
                             double lon,
                             const std::vector<std::string> &priority_list,
                             const std::string &lang_override) {
  std::string key = coords_key(lat, lon, priority_list, lang_override);

  nlohmann::json cached;
  if (GEO_CACHE.get(key, cached)) {
    // return immediate ready future
    return std::async(std::launch::deferred, [cached]() { return cached; })
        .share();
  }

  // Launch async task
  return std::async(std::launch::async,
                    [&geocoder, lat, lon, priority_list, lang_override, key]() {
                      regeocode::Coordinates coords{lat, lon};
                      auto result = geocoder.reverse_geocode_fallback(
                          coords, priority_list, lang_override);
                      GEO_CACHE.put(key, result);
                      return result;
                    })
      .share();
}

/* ---------------------------
   Einzeldatei-Verarbeitung
   --------------------------- */

static std::string get_image_timestamp(const fs::path &file_path,
                                        const Exiv2::ExifData &exifData) {
  // 1. Try GPS Date/Time
  auto itDate = exifData.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSDateStamp"));
  auto itTime = exifData.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSTimeStamp"));

  if (itDate != exifData.end() && itTime != exifData.end()) {
    std::string date_str = itDate->toString(); // YYYY:MM:DD
    std::replace(date_str.begin(), date_str.end(), ':', '-');
    
    // GPS Time is often 3 rationals
    std::string time_raw = itTime->toString();
    std::stringstream ss(time_raw);
    std::vector<std::string> parts;
    std::string token;
    while (ss >> token) parts.push_back(token);
    
    if (parts.size() >= 3) {
      int h = static_cast<int>(rational_token_to_double(parts[0]));
      int m = static_cast<int>(rational_token_to_double(parts[1]));
      int s = static_cast<int>(rational_token_to_double(parts[2]));
      char time_buf[20];
      std::snprintf(time_buf, sizeof(time_buf), "%02d%02d%02d", h, m, s);
      return date_str + "_" + time_buf;
    }
  }

  // 2. Fallback to Exif.Photo.DateTimeOriginal
  auto itOrig = exifData.findKey(Exiv2::ExifKey("Exif.Photo.DateTimeOriginal"));
  if (itOrig != exifData.end()) {
    std::string ts = itOrig->toString(); // YYYY:MM:DD HH:MM:SS
    if (ts.length() >= 19) {
      std::string date = ts.substr(0, 10);
      std::replace(date.begin(), date.end(), ':', '-');
      std::string time = ts.substr(11, 2) + ts.substr(14, 2) + ts.substr(17, 2);
      return date + "_" + time;
    }
  }

  // 3. Fallback to File System Time
  auto ftime = fs::last_write_time(file_path);
  auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
      ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
  std::time_t tt = std::chrono::system_clock::to_time_t(sctp);
  // gmtime_r/gmtime_s instead of std::gmtime: the latter returns a pointer to
  // shared static storage, which races now that files are processed in
  // parallel.
  std::tm gmt_buf{};
#if defined(_WIN32)
  gmtime_s(&gmt_buf, &tt);
#else
  gmtime_r(&tt, &gmt_buf);
#endif
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d_%H%M%S", &gmt_buf);
  return std::string(buf);
}

static void
process_image_file(const fs::path &file_path,
                   regeocode::ReverseGeocoder &geocoder,
                   const std::vector<std::string> &priority_list,
                   const std::string &lang_override,
                   const std::optional<std::string> &copyright_opt,
                   bool rename_mode) {
  try {
    fs::path current_path = file_path;
    std::cout << "Processing: " << current_path << std::endl;
    auto image = Exiv2::ImageFactory::open(current_path.string());
    if (!image.get()) {
      std::cerr << "  Unable to open image: " << file_path << std::endl;
      return;
    }
    image->readMetadata();

    Exiv2::ExifData &exifData = image->exifData();
    Exiv2::IptcData &iptcData = image->iptcData();
    Exiv2::XmpData &xmpData = image->xmpData();

    // -------------------------
    // TITLE FROM FILENAME
    // -------------------------
    std::string stem = current_path.stem().string();
    if (!stem.empty()) {
      // Replace underscores with spaces
      std::replace(stem.begin(), stem.end(), '_', ' ');
      // Write to Xmp.dc.title (standard Title field)
      // Note: Xmp.dc.title is a LangAlt field, lang="x-default" is common
      xmpData["Xmp.dc.title"] = "lang=\"x-default\" " + stem;
    }

    // GPS keys
    auto itLat = exifData.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSLatitude"));
    auto itLon = exifData.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSLongitude"));
    auto itLatRef =
        exifData.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSLatitudeRef"));
    auto itLonRef =
        exifData.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSLongitudeRef"));

    if (itLat == exifData.end() || itLon == exifData.end()) {
      std::cout << "  No GPS EXIF found, skipping reverse-geocode.\n";
    } else {
      std::string lat_str = itLat->toString();
      std::string lon_str = itLon->toString();
      std::optional<std::string> lat_ref =
          (itLatRef != exifData.end())
              ? std::optional<std::string>(itLatRef->toString())
              : std::nullopt;
      std::optional<std::string> lon_ref =
          (itLonRef != exifData.end())
              ? std::optional<std::string>(itLonRef->toString())
              : std::nullopt;

      auto lat_opt = parse_exif_gps_to_decimal(lat_str, lat_ref);
      auto lon_opt = parse_exif_gps_to_decimal(lon_str, lon_ref);

      if (!lat_opt || !lon_opt) {
        std::cerr << "  Failed to parse GPS coordinates for " << file_path
                  << std::endl;
      } else {
        double lat = *lat_opt;
        double lon = *lon_opt;

        // Start async reverse-geocode (cached)
        auto geo_future = async_reverse_geocode_cached(
            geocoder, lat, lon, priority_list, lang_override);

        // Wait for result
        nlohmann::json result = geo_future.get();

        // Extract address fields robustly
        std::string address_english, address_local, country_code, country,
            state, city, subjects;
        if (result.contains("result") && result["result"].is_object()) {
          auto &res = result["result"];
          if (res.contains("address_english") &&
              res["address_english"].is_string())
            address_english = res["address_english"].get<std::string>();
          if (res.contains("address_local") && res["address_local"].is_string())
            address_local = res["address_local"].get<std::string>();
          if (res.contains("country_code") && res["country_code"].is_string()) {
            country_code = res["country_code"].get<std::string>();
            subjects = country_code + ",";
            iptcData["Iptc.Application2.CountryCode"] = country_code;
            xmpData["Xmp.photoshop.CountryCode"] = country_code;

            // Fetch additional country info from country_info adapter
            const std::vector<std::string> ci_strat = {"country_info"};
            regeocode::Coordinates ci_coords{lat, lon, country_code};
            auto ci_result = geocoder.reverse_geocode_fallback(ci_coords, ci_strat, lang_override);

            if (ci_result.contains("result") && ci_result["result"].is_object()) {
              auto &ci_res = ci_result["result"];
              if (ci_res.contains("data") && ci_res["data"].is_object()) {
                auto &ci_attr = ci_res["data"];
                
                // Xmp.photoshop.Continent
                if (ci_attr.contains("continents") && ci_attr["continents"].is_string()) {
                  xmpData["Xmp.photoshop.Continent"] = ci_attr["continents"].get<std::string>();
                }
                // Xmp.photoshop.Country
                if (ci_attr.contains("name_common") && ci_attr["name_common"].is_string()) {
                  xmpData["Xmp.photoshop.Country"] = ci_attr["name_common"].get<std::string>();
                }
                // Xmp.photoshop.Cca2
                if (ci_attr.contains("cca2") && ci_attr["cca2"].is_string()) {
                  xmpData["Xmp.photoshop.Cca2"] = ci_attr["cca2"].get<std::string>();
                }
                // Xmp.photoshop.Cca3
                if (ci_attr.contains("cca3") && ci_attr["cca3"].is_string()) {
                  xmpData["Xmp.photoshop.Cca3"] = ci_attr["cca3"].get<std::string>();
                }
                // Xmp.photoshop.Capital
                if (ci_attr.contains("capital") && ci_attr["capital"].is_string()) {
                  xmpData["Xmp.photoshop.Capital"] = ci_attr["capital"].get<std::string>();
                }
              }
            }
          }

          if (res.contains("attributes") && res["attributes"].is_object()) {
            auto &attr = res["attributes"];
            if (attr.contains("country") && attr["country"].is_string()) {
              country = attr["country"].get<std::string>();
              // Only write if not already set by country_info
              if (xmpData.findKey(Exiv2::XmpKey("Xmp.photoshop.Country")) ==
                  xmpData.end()) {
                xmpData["Xmp.photoshop.Country"] = country;
              }
              subjects += country + ",";
              iptcData["Iptc.Application2.Country"] = country;
            }
            if (attr.contains("state") && attr["state"].is_string()) {
              state = attr["state"].get<std::string>();
              xmpData["Xmp.photoshop.State"] = state;
              subjects += state + ",";
              iptcData["Iptc.Application2.State"] = state;
            }
            if (attr.contains("city") && attr["city"].is_string()) {
              city = attr["city"].get<std::string>();
              xmpData["Xmp.photoshop.City"] = city;
              subjects += city;
              iptcData["Iptc.Application2.City"] = city;
            }
          }
        }


        // -------------------------
        // Timezone block (optimized & robust)
        // -------------------------
        {
          const std::vector<std::string> tz = {"timezone"};
          // Use cached async wrapper as well
          auto tz_future = async_reverse_geocode_cached(geocoder, lat, lon, tz,
                                                        lang_override);
          nlohmann::json timezone_result = tz_future.get();

          std::string timezone = "";
          if (timezone_result.contains("result") &&
              timezone_result["result"].contains("data") &&
              timezone_result["result"]["data"].contains("timezone_id") &&
              timezone_result["result"]["data"]["timezone_id"].is_string()) {
            timezone = timezone_result["result"]["data"]["timezone_id"]
                           .get<std::string>();
          }
          xmpData["Xmp.photoshop.Timezone"] = timezone;
        }

        // Write XMP address fields (overwrite)
        if (!address_english.empty())
          xmpData["Xmp.dc.AddressEnglish"] = address_english;
        if (!address_local.empty())
          xmpData["Xmp.dc.AddressLocal"] = address_local;
        if (!country_code.empty())
          xmpData["Xmp.dc.CountryCode"] = country_code;
      }
    }

    // Copyright writing if requested (overwrite existing)
    if (copyright_opt) {
      const std::string &cp = *copyright_opt;
      exifData["Exif.Image.Copyright"] = cp;
      iptcData["Iptc.Application2.Copyright"] = cp;
      xmpData["Xmp.dc.rights"] = cp;
      xmpData["Xmp.plus.CopyrightOwner"] = cp;
      std::cout << "  Wrote copyright metadata.\n";
    }

    // Commit metadata
    image->setExifData(exifData);
    image->setIptcData(iptcData);
    image->setXmpData(xmpData);
    image->writeMetadata();

    // -------------------------
    // RENAME BLOCK
    // -------------------------
    if (rename_mode) {
      std::string timestamp = get_image_timestamp(current_path, exifData);
      std::string ext = current_path.extension().string();
      std::transform(ext.begin(), ext.end(), ext.begin(),
                     [](unsigned char c) { return std::tolower(c); });

      fs::path new_path = current_path.parent_path() / (timestamp + ext);

      // Avoid overwriting existing files
      int counter = 1;
      while (fs::exists(new_path) && new_path != current_path) {
        new_path = current_path.parent_path() /
                   (timestamp + "_" + std::to_string(counter++) + ext);
      }

      if (new_path != current_path) {
        fs::rename(current_path, new_path);
        std::cout << "  Renamed: " << current_path.filename() << " -> "
                  << new_path.filename() << std::endl;
      }
    }

  } catch (const Exiv2::Error &e) {
    std::cerr << "  Exiv2 error for file " << file_path << ": " << e.what()
              << std::endl;
  } catch (const std::exception &e) {
    std::cerr << "  Error processing file " << file_path << ": " << e.what()
              << std::endl;
  }
}

/* ---------------------------
   Parallelitaet (portabel)
   --------------------------- */

/**
 * @brief Runs func over every element of range, in parallel where available.
 *
 * Uses std::for_each(std::execution::par, ...) when the standard library
 * provides a PSTL backend (libstdc++), otherwise spreads the work over
 * std::thread. The fallback keeps the CLI parallel on macOS instead of
 * silently degrading to a serial loop.
 */
template <typename Range, typename Func>
static void parallel_for_each(Range &range, Func func) {
#if defined(__cpp_lib_execution) && defined(__cpp_lib_parallel_algorithm)
  std::for_each(std::execution::par, range.begin(), range.end(), func);
#else
  const size_t count = range.size();
  if (count == 0)
    return;

  const unsigned hw = std::thread::hardware_concurrency();
  const size_t workers = std::min<size_t>(count, hw == 0 ? 4u : hw);

  std::atomic<size_t> next{0};
  auto worker = [&]() {
    for (size_t i = next.fetch_add(1); i < count; i = next.fetch_add(1))
      func(range[i]);
  };

  std::vector<std::thread> threads;
  threads.reserve(workers > 0 ? workers - 1 : 0);
  for (size_t w = 1; w < workers; ++w)
    threads.emplace_back(worker);
  worker(); // the calling thread participates as well
  for (auto &t : threads)
    t.join();
#endif
}

/* ---------------------------
   Ordnerverarbeitung (parallel)
   --------------------------- */

static void process_folder(const fs::path &folder, bool recursive,
                           regeocode::ReverseGeocoder &geocoder,
                           const std::vector<std::string> &priority_list,
                           const std::string &lang_override,
                           const std::optional<std::string> &copyright_opt,
                           bool rename_mode) {
  if (!fs::exists(folder) || !fs::is_directory(folder)) {
    std::cerr << "Folder does not exist or is not a directory: " << folder
              << std::endl;
    return;
  }

  std::vector<fs::path> files;
  if (recursive) {
    for (auto const &entry : fs::recursive_directory_iterator(folder)) {
      if (entry.is_regular_file() && is_image_file(entry.path()))
        files.push_back(entry.path());
    }
  } else {
    for (auto const &entry : fs::directory_iterator(folder)) {
      if (entry.is_regular_file() && is_image_file(entry.path()))
        files.push_back(entry.path());
    }
  }

  // Parallel processing: each file processed independently
  parallel_for_each(files, [&](const fs::path &p) {
    process_image_file(p, geocoder, priority_list, lang_override,
                       copyright_opt, rename_mode);
  });
}

/* ---------------------------
   MAIN
   --------------------------- */

int main(int argc, char **argv) {
  CLI::App app{"Reverse Geocoding CLI (optimized)"};

  double lat = 0.0, lon = 0.0;
  std::string config_path = "re-geocode.ini";
  std::string strategy_raw = "opencage,nominatim,google,bing";
  std::string api_name = "";
  std::string lang_override = "";
  bool batch_mode = false;

  std::string folder_path = "";
  bool recursive = false;
  bool rename_mode = false;
  std::string copyright_text = "";

  app.add_option("--lat", lat, "Latitude");
  app.add_option("--lon", lon, "Longitude");
  app.add_option("--config", config_path, "Config file");
  app.add_option("--strategy", strategy_raw,
                 "Comma-separated list of APIs (Priority List)");
  app.add_option("--api", api_name, "API Name (Overrides strategy)");
  app.add_option("--lang", lang_override, "Language");
  app.add_flag("--batch", batch_mode, "Run a demo batch process");

  app.add_option("--folder", folder_path, "Folder to scan for images");
  app.add_flag("--rekursive", recursive, "Scan folder recursively");
  app.add_flag("--rename", rename_mode, "Rename files by timestamp");
  app.add_option("--copyright", copyright_text,
                 "Copyright text to write into metadata");

  CLI11_PARSE(app, argc, argv);

  // Apply defaults for empty strings where appropriate
  config_path = default_if_empty(config_path, "re-geocode.ini");
  strategy_raw = default_if_empty(strategy_raw, "nominatim");
  // lang_override left as-is (empty means no override)

  try {
    // Load config
    regeocode::ConfigLoader loader(config_path);
    auto config_result = loader.load();

    // Instantiate adapters (same order as before)
    std::vector<regeocode::ApiAdapterPtr> adapters;
    adapters.push_back(std::make_unique<regeocode::NominatimAdapter>());
    adapters.push_back(std::make_unique<regeocode::GoogleAdapter>());
    adapters.push_back(std::make_unique<regeocode::OpenCageAdapter>());
    adapters.push_back(std::make_unique<regeocode::BingAdapter>());
    adapters.push_back(std::make_unique<regeocode::CountryInfoAdapter>());
    adapters.push_back(std::make_unique<regeocode::GeoNamesTimezoneAdapter>());
    adapters.push_back(std::make_unique<regeocode::GeoNamesWikipediaAdapter>());
    adapters.push_back(std::make_unique<regeocode::OpenWeatherAdapter>());
    adapters.push_back(std::make_unique<regeocode::PollutionAdapter>());
    adapters.push_back(std::make_unique<regeocode::MareaTidesAdapter>());
    adapters.push_back(std::make_unique<regeocode::TidesAdapter>());
    adapters.push_back(std::make_unique<regeocode::SeaWeatherAdapter>());

    auto client = std::make_unique<regeocode::HttpClient>();

    regeocode::ReverseGeocoder geocoder(std::move(config_result.apis),
                                        std::move(adapters), std::move(client),
                                        config_result.quota_file_path);

    // Priority list logic (--api overrides --strategy)
    std::vector<std::string> priority_list;
    if (!api_name.empty()) {
      priority_list.push_back(api_name);
    } else {
      priority_list = parse_list(strategy_raw);
    }

    // Folder mode (overrides single/batch)
    if (!folder_path.empty()) {
      std::optional<std::string> cp_opt =
          copyright_text.empty() ? std::nullopt
                                 : std::optional<std::string>(copyright_text);
      process_folder(fs::path(folder_path), recursive, geocoder,
                     priority_list, lang_override, cp_opt, rename_mode);
      return 0;
    }

    // Batch demo
    if (batch_mode) {
      std::cout << "Starting DEMO Batch Processing...\n";
      std::vector<regeocode::Coordinates> batch_inputs = {
          {48.1351, 11.5820}, // Munich
          {52.5200, 13.4050}, // Berlin
          {48.8566, 2.3522},  // Paris
          {48.2082, 16.3738}, // Vienna
          {40.7128, -74.0060} // New York
      };
      auto results = geocoder.batch_reverse_geocode(batch_inputs, priority_list,
                                                    lang_override);
      nlohmann::json batch_output = results;
      std::cout << batch_output.dump(4) << std::endl;
      return 0;
    }

    // Single mode
    if (lat == 0.0 && lon == 0.0) {
      std::cerr << "Error: --lat and --lon required for single mode\n";
      return 1;
    }
    nlohmann::json result = geocoder.reverse_geocode_fallback(
        {lat, lon}, priority_list, lang_override);
    std::cout << result.dump(4) << std::endl;

  } catch (const std::exception &e) {
    std::cerr << "Fatal Error: " << e.what() << std::endl;
    return 1;
  }

  return 0;
}
