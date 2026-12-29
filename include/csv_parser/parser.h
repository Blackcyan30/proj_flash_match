#include <string>
#include <span>

class CsvParser {
 public:
  CsvParser(const std::string_view& filename);

  std::span<std::string_view> parse();

 private:
  std::string_view filename;
};