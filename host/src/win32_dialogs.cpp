#ifdef _WIN32

#include "win32_dialogs.hpp"
#include "win32_utf8.hpp"

#include <shobjidl.h>
#include <wil/com.h>

#include <iterator>

namespace tonemap::host {

std::vector<std::string> open_audio_file_dialog(HWND owner, bool multiple) {
    std::vector<std::string> results;
    wil::com_ptr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) {
        return results;
    }

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    opts |= FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST;
    if (multiple) opts |= FOS_ALLOWMULTISELECT;
    dlg->SetOptions(opts);

    static const COMDLG_FILTERSPEC kFilters[] = {
        {L"Audio Files",
         L"*.flac;*.wav;*.mp3;*.m4a;*.m4b;*.aac;*.adts;*.opus;*.ogg;*.oga;"
         L"*.wv;*.ape;*.tak;*.tta;*.shn;*.mpc;*.dsf;*.dff;*.aiff;*.aif;*.aifc;"
         L"*.caf;*.w64;*.rf64;*.au;*.snd;*.alac;*.ac3;*.eac3;*.dts;*.thd;*.mlp;"
         L"*.mp2;*.m2a;*.wma;*.amr;*.oma;*.ra;*.mka"},
        {L"Video / Containers",
         L"*.mp4;*.mkv;*.mov;*.webm;*.avi;*.ts;*.m2ts;*.flv;*.vob;*.m4v;*.wmv"},
        {L"All Files", L"*.*"},
    };
    dlg->SetFileTypes(static_cast<UINT>(std::size(kFilters)), kFilters);
    dlg->SetTitle(L"Open Audio File — Tonemap");

    if (SUCCEEDED(dlg->Show(owner))) {
        wil::com_ptr<IShellItemArray> items;
        if (SUCCEEDED(dlg->GetResults(&items))) {
            DWORD count = 0;
            items->GetCount(&count);
            for (DWORD i = 0; i < count; ++i) {
                wil::com_ptr<IShellItem> item;
                if (SUCCEEDED(items->GetItemAt(i, &item))) {
                    wil::unique_cotaskmem_string path;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                        results.push_back(wide_to_utf8(path.get()));
                    }
                }
            }
        }
    }
    return results;
}

std::optional<std::string> save_png_file_dialog(HWND owner, std::string_view default_name) {
    wil::com_ptr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) {
        return std::nullopt;
    }

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT);

    static const COMDLG_FILTERSPEC kFilters[] = {
        {L"PNG Image", L"*.png"},
    };
    dlg->SetFileTypes(1, kFilters);
    dlg->SetDefaultExtension(L"png");
    dlg->SetFileName(utf8_to_wide(default_name).c_str());
    dlg->SetTitle(L"Export Spectrogram PNG — Tonemap");

    if (SUCCEEDED(dlg->Show(owner))) {
        wil::com_ptr<IShellItem> item;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            wil::unique_cotaskmem_string path;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                return wide_to_utf8(path.get());
            }
        }
    }
    return std::nullopt;
}

}  // namespace tonemap::host

#endif  // _WIN32
