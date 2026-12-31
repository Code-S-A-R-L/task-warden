#include "hooks/test_only.h"

#include "hooks/app_instance.h"

#include "app/seams.h"

namespace app::hooks {

void setInstanceName(const std::wstring& name) {
    std::wstring suffix;
    for (const wchar_t ch : name)
        if (iswalnum(ch)) suffix += ch;
    if (!suffix.empty()) suffix.insert(0, L".");
    if (!seam::instanceSuffix.set(std::move(suffix)))
        tw::endOnMisuse("setInstanceName() was called twice, or after something had asked for the name");
}

}   // namespace app::hooks
