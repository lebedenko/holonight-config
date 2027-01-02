#include <holonight/config/config.h>

int main() {
  using namespace HoloNight::Config;
  const auto snapshot = parseDocument("version = 2\n[theme]\naccent = 'red'\n");
  if (!snapshot) {
    return 1;
  }
  const auto navigation = decodeInputDocument(*snapshot.value);
  if (!navigation || *navigation.value != InputProfile::Standard) {
    return 7;
  }
  const auto pointer = parseDocument("version=1\ndevices=[]");
  if (!pointer || !decodePointer(*pointer.value)) return 9;
  const auto shortcut = normalizeShortcut("alt+Enter");
  if (!shortcut || *shortcut.value != "Alt+Return") {
    return 8;
  }
  TableEdit edit{
      .key = {"items"},
      .baseline = *snapshot.value,
      .rows = {{.fields = {{{"path"}, std::string{"/data"}}}}},
  };
  auto added = patchTables(*snapshot.value, edit);
  if (!added.snapshot || tableEntries(*added.snapshot, edit.key).value->size() != 1) {
    return 6;
  }
  const auto decoded = decodeAppearanceDocument(*snapshot.value);
  if (!decoded || decoded.value->appearance.theme.accent != "red") {
    return 2;
  }
  if (resolveDocumentTarget({})) {
    return 5;
  }
  const auto staged = stageAppearanceDocument({}, {});
  if (staged.result.status != SaveStatus::StorageFailure || staged.previous.has_value()) {
    return 4;
  }
  const auto patched = patchDocument(
      *snapshot.value,
      {{.key = {"theme", "accent"}, .baseline = snapshot.value->value({"theme", "accent"}), .pending = std::nullopt}},
      appearanceDocumentSchema());
  return patched.status == SaveStatus::Success &&
                 decodeAppearanceDocument(*patched.snapshot).value->appearance == defaults()
             ? 0
             : 3;
}
