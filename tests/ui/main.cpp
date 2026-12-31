#include "platform/pdf_document.h"
#include "sample_image.h"
#include "test.h"

#include <windows.h>

#include <commctrl.h>

#include <cstdio>
#include <iostream>

int main(int argc, char** argv)
{
    // アプリと同じく、UI スレッドは STA にする。
    iv::test::Ok(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    const INITCOMMONCONTROLSEX controls{sizeof controls, ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    const int result = iv::test::Run(argc, argv);
    CoUninitialize();
    std::cout.flush();
    std::cerr.flush();
    fflush(nullptr);
    iv::EndProcessAfterPdf(result);
    return result;
}
