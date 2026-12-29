#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <holonight/config/appearance_document.h>
#include <holonight/config/test_support.h>
#include <iostream>
#include <stdexcept>

using namespace HoloNight::Config;

namespace {
template <class Operation>
void measure(std::string_view name, Operation operation, int iterations = 1) {
  using Clock = std::chrono::steady_clock;
  std::array<double, 7> samples{};
  for (int run = -1; run < 7; ++run) {
    const auto start = Clock::now();
    for (int i = 0; i < iterations; ++i) {
      if (!operation()) throw std::runtime_error(std::string{name});
    }
    if (run >= 0) samples[run] = std::chrono::duration<double, std::micro>(Clock::now() - start).count() / iterations;
  }
  std::ranges::sort(samples);
  std::cout << ' ' << name << '=' << samples[3] << std::flush;
}

void benchmark(int count) {
  std::string bytes = "label=\"\"\"é\n[other]\n\"\"\"\n";
  for (int i = 0; i < count; ++i) bytes += "k" + std::to_string(i) + "=1\n";
  bytes += "[nested]\na=1\n[[rows]]\nx=1\n";
  auto doc = parseDocument(bytes).value.value();
  const Value one{1}, two{2};
  const EditBatch replace{{{"k0"}, one, two}}, root{{{"new"}, {}, two}}, nested{{{"nested", "b"}, {}, two}};
  EditBatch batch;
  for (int i = 0; i < count; i += 10) batch.push_back({{"k" + std::to_string(i)}, one, two});
  const NamedTableEdits remove{{{"nested"}, namedFields(doc, {"nested"}), true}};
  const TableEdit rows{{"rows"}, doc, {{0, {{{"x"}, two}}}}, {}};
  std::cout << count << " keys (us)";
  measure("parse", [&] { return parseDocument(bytes); });
  auto success = [](const SaveResult& result) { return result.status == SaveStatus::Success; };
  measure("replace", [&] { return success(patchDocument(doc, replace)); });
  measure("root", [&] { return success(patchDocument(doc, root)); });
  measure("nested", [&] { return success(patchDocument(doc, nested)); });
  measure("batch", [&] { return success(patchDocument(doc, batch)); });
  measure("lookup", [&] { return namedFields(doc, {"nested"}).size() == 1; }, 20);
  measure("remove", [&] { return success(patchNamedTables(doc, remove, {})); });
  measure("rows", [&] { return success(patchTables(doc, rows)); });
  TestSupport::TemporaryDirectory directory;
  auto path = directory.child("bench.toml");
  std::ofstream(path) << bytes;
  EditBatch change = replace;
  measure("save", [&] {
    const bool ok = success(saveDocument(path, change));
    std::swap(change.front().baseline, change.front().pending);
    return ok;
  });
  std::cout << '\n';
}
}  // namespace
int main() {
  auto bytes = TestSupport::validDocument();
  bytes.replace(bytes.find('1'), 1, "2");
  const auto doc = parseDocument(bytes).value.value();
  measure("appearance_us", [&] { return decodeAppearanceDocument(doc); }, 1000);
  std::cout << '\n';
  for (int count : {500, 1000, 2000, 4000, 8000}) benchmark(count);
}
