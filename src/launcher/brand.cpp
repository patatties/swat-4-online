// Copies the icon of the user's own Swat4.exe into a copy of the launcher, so the exe
// shows the SWAT 4 icon without the icon ever being stored in this repository.
#include "brand.h"

#include <windows.h>

#include <vector>

namespace {

struct IconCopy {
    HANDLE update;
    HMODULE src;
    bool groupDone = false;
};

BOOL CALLBACK CopyIcon(HMODULE mod, LPCWSTR type, LPWSTR name, LONG_PTR param) {
    auto* c = reinterpret_cast<IconCopy*>(param);
    HRSRC r = FindResourceW(mod, name, type);
    if (!r) return TRUE;
    HGLOBAL g = LoadResource(mod, r);
    void* data = LockResource(g);
    DWORD size = SizeofResource(mod, r);
    if (!data || !size) return TRUE;
    // Only the first icon group becomes the exe's icon (id 1); its icon images keep their ids.
    if (type == RT_GROUP_ICON) {
        if (c->groupDone) return TRUE;
        c->groupDone = true;
        UpdateResourceW(c->update, RT_GROUP_ICON, MAKEINTRESOURCEW(1), MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
                        data, size);
    } else {
        UpdateResourceW(c->update, RT_ICON, name, MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL), data, size);
    }
    return TRUE;
}

}  // namespace

int BrandWithIcon(const std::wstring& iconSourceExe, const std::wstring& targetExe) {
    HMODULE src = LoadLibraryExW(iconSourceExe.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!src) return 2;
    HANDLE up = BeginUpdateResourceW(targetExe.c_str(), FALSE);
    if (!up) {
        FreeLibrary(src);
        return 3;
    }
    IconCopy c{up, src};
    EnumResourceNamesW(src, RT_ICON, CopyIcon, reinterpret_cast<LONG_PTR>(&c));
    EnumResourceNamesW(src, RT_GROUP_ICON, CopyIcon, reinterpret_cast<LONG_PTR>(&c));
    FreeLibrary(src);
    if (!c.groupDone) {
        EndUpdateResourceW(up, TRUE);
        return 4;  // no icon in the source exe
    }
    return EndUpdateResourceW(up, FALSE) ? 0 : 5;
}
