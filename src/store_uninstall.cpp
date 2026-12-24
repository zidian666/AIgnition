#include "platform.hpp"

#include <asyncinfo.h>
#include <roapi.h>
#ifdef __MINGW32__
// MinGW aliases both WinRT boolean and BYTE to unsigned char, duplicating IReference<BYTE>.
#define ____FIReference_1_boolean_INTERFACE_DEFINED__
#endif
#include <windows.management.deployment.h>
#include <winstring.h>

#include <memory>

namespace ai::detail {
namespace {

struct RuntimeApartment {
    HRESULT status = RoInitialize(RO_INIT_SINGLETHREADED);
    ~RuntimeApartment() { if (SUCCEEDED(status)) RoUninitialize(); }
};

struct ReleaseInterface {
    void operator()(IUnknown* object) const { object->Release(); }
};

} // namespace

DWORD removeStorePackage(const std::wstring& fullName) {
    using namespace ABI::Windows::Management::Deployment;
    const RuntimeApartment apartment;
    if (FAILED(apartment.status)) return static_cast<DWORD>(apartment.status);

    HSTRING_HEADER classHeader{}, packageHeader{};
    HSTRING managerClass{}, packageName{};
    const auto className = std::wstring_view(RuntimeClass_Windows_Management_Deployment_PackageManager);
    auto status = WindowsCreateStringReference(className.data(), static_cast<UINT32>(className.size()),
                                               &classHeader, &managerClass);
    if (FAILED(status)) return static_cast<DWORD>(status);
    status = WindowsCreateStringReference(fullName.c_str(), static_cast<UINT32>(fullName.size()),
                                          &packageHeader, &packageName);
    if (FAILED(status)) return static_cast<DWORD>(status);

    IInspectable* instance = nullptr;
    status = RoActivateInstance(managerClass, &instance);
    if (FAILED(status)) return static_cast<DWORD>(status);
    const std::unique_ptr<IInspectable, ReleaseInterface> object(instance);
    IPackageManager* manager = nullptr;
    status = instance->QueryInterface(IID_PPV_ARGS(&manager));
    if (FAILED(status)) return static_cast<DWORD>(status);
    const std::unique_ptr<IPackageManager, ReleaseInterface> packageManager(manager);

    using Removal = ABI::Windows::Foundation::IAsyncOperationWithProgress<DeploymentResult*, DeploymentProgress>;
    Removal* removal = nullptr;
    status = manager->RemovePackageAsync(packageName, &removal);
    if (FAILED(status)) return static_cast<DWORD>(status);
    const std::unique_ptr<Removal, ReleaseInterface> operation(removal);
    IAsyncInfo* info = nullptr;
    status = removal->QueryInterface(IID_PPV_ARGS(&info));
    if (FAILED(status)) return static_cast<DWORD>(status);
    const std::unique_ptr<IAsyncInfo, ReleaseInterface> job(info);
    for (;;) {
        AsyncStatus state{};
        status = info->get_Status(&state);
        if (FAILED(status)) return static_cast<DWORD>(status);
        if (state == AsyncStatus::Completed) return ERROR_SUCCESS;
        if (state == AsyncStatus::Canceled) return ERROR_CANCELLED;
        if (state == AsyncStatus::Error) {
            HRESULT error = E_FAIL;
            status = info->get_ErrorCode(&error);
            return static_cast<DWORD>(FAILED(status) ? status : error);
        }
        Sleep(150);
    }
}

} // namespace ai::detail
