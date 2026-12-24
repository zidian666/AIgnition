#include "platform.hpp"

#include <asyncinfo.h>
#include <roapi.h>
#ifdef __MINGW32__
// MinGW aliases both WinRT boolean and BYTE to unsigned char, duplicating IReference<BYTE>.
#define ____FIReference_1_boolean_INTERFACE_DEFINED__
#endif
#include <windows.management.deployment.h>
#include <shlwapi.h>
#include <winstring.h>

#include <memory>

namespace ai {
namespace {

using namespace ABI::Windows::Management::Deployment;
using namespace ABI::Windows::Foundation;
using Deployment = IAsyncOperationWithProgress<DeploymentResult*, DeploymentProgress>;

struct RuntimeApartment {
    HRESULT status = RoInitialize(RO_INIT_SINGLETHREADED);
    ~RuntimeApartment() { if (SUCCEEDED(status)) RoUninitialize(); }
};

struct ReleaseInterface {
    void operator()(IUnknown* object) const { object->Release(); }
};

DWORD deployStorePackage(const auto& start) {
    const RuntimeApartment apartment;
    if (FAILED(apartment.status)) return static_cast<DWORD>(apartment.status);

    HSTRING_HEADER classHeader{};
    HSTRING managerClass{};
    const auto className = std::wstring_view(RuntimeClass_Windows_Management_Deployment_PackageManager);
    auto status = WindowsCreateStringReference(className.data(), static_cast<UINT32>(className.size()),
                                               &classHeader, &managerClass);
    if (FAILED(status)) return static_cast<DWORD>(status);

    IInspectable* instance = nullptr;
    status = RoActivateInstance(managerClass, &instance);
    if (FAILED(status)) return static_cast<DWORD>(status);
    const std::unique_ptr<IInspectable, ReleaseInterface> object(instance);
    IPackageManager* manager = nullptr;
    status = instance->QueryInterface(IID_PPV_ARGS(&manager));
    if (FAILED(status)) return static_cast<DWORD>(status);
    const std::unique_ptr<IPackageManager, ReleaseInterface> packageManager(manager);

    Deployment* deployment = nullptr;
    status = start(manager, &deployment);
    if (FAILED(status)) return static_cast<DWORD>(status);
    const std::unique_ptr<Deployment, ReleaseInterface> operation(deployment);
    IAsyncInfo* info = nullptr;
    status = deployment->QueryInterface(IID_PPV_ARGS(&info));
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

} // namespace

DWORD installStorePackage(const fs::path& package) {
    wchar_t url[32768]{};
    DWORD length = std::size(url);
    const auto result = UrlCreateFromPathW(package.c_str(), url, &length, 0);
    if (FAILED(result)) return static_cast<DWORD>(result);
    return deployStorePackage([&](IPackageManager* manager, Deployment** operation) {
        HSTRING_HEADER uriHeader{}, urlHeader{};
        HSTRING uriClass{}, address{};
        const auto className = std::wstring_view(RuntimeClass_Windows_Foundation_Uri);
        auto status = WindowsCreateStringReference(className.data(), static_cast<UINT32>(className.size()),
                                                   &uriHeader, &uriClass);
        if (FAILED(status)) return status;
        status = WindowsCreateStringReference(url, length, &urlHeader, &address);
        if (FAILED(status)) return status;

        IUriRuntimeClassFactory* uriFactory = nullptr;
        status = RoGetActivationFactory(uriClass, IID_PPV_ARGS(&uriFactory));
        if (FAILED(status)) return status;
        const std::unique_ptr<IUriRuntimeClassFactory, ReleaseInterface> factory(uriFactory);
        IUriRuntimeClass* packageUri = nullptr;
        status = uriFactory->CreateUri(address, &packageUri);
        if (FAILED(status)) return status;
        const std::unique_ptr<IUriRuntimeClass, ReleaseInterface> uri(packageUri);
        return manager->AddPackageAsync(packageUri, nullptr, DeploymentOptions_None, operation);
    });
}

namespace detail {

DWORD removeStorePackage(const std::wstring& fullName) {
    HSTRING_HEADER header{};
    HSTRING packageName{};
    const auto status = WindowsCreateStringReference(fullName.c_str(), static_cast<UINT32>(fullName.size()),
                                                     &header, &packageName);
    if (FAILED(status)) return static_cast<DWORD>(status);
    return deployStorePackage([&](IPackageManager* manager, Deployment** operation) {
        return manager->RemovePackageAsync(packageName, operation);
    });
}

} // namespace detail
} // namespace ai
