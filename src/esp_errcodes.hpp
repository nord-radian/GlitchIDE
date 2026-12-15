#pragma once

#include <string>
#include <vector>

// The error code tables of ESP-IDF: err_codes_extract.py (headers to CSV) and err_codes_to_c.py (CSV to C source).
namespace esp::errcodes {

// Error codes defined by `#define ESP_ERR_*` in the headers, resolved to numbers, as CSV text
// (name,value,file,comment with CRLF line ends). `context_headers` are read for base values only.
// `base_path` is used for the file column. Returns false with `error` on failure.
bool extract_csv(const std::vector<std::string>& headers, const std::vector<std::string>& context_headers,
                 const std::string& base_path, bool validate, std::string& csv, std::string& error);

// The C source that puts the codes of a component into the esp_err_msg_tbl section.
// `headers` are the include paths of the headers; when empty they are taken from the CSV file column.
bool generate_c(const std::string& csv_text, const std::string& component, const std::vector<std::string>& headers,
                int current_year, std::string& source, std::string& error);

} // namespace esp::errcodes
