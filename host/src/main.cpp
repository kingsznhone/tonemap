#include "tonemap/engine.hpp"

#include <iostream>

int main(int argc, char** argv) {
    tonemap::Engine engine;

    // TODO(Phase 1): Initialize cross-platform native WebView host (CHOC / Saucer):
    //   - Windows: Edge WebView2
    //   - macOS:   WKWebView
    //   - Linux:   WebKitGTK 4.1
    //   1. Register custom scheme handler `tonemap://tile/{docId}/{gen}/{lod}/{x}`
    //   2. Bind JSON-RPC control bridge to `engine`
    //   3. Hook native OS file drag-and-drop paths -> emit `file.dropped`

    std::cout << "Tonemap native host prototype initialized (args=" << argc << ")\n";
    if (argc > 1) {
        if (auto meta = engine.open_document(argv[1])) {
            std::cout << "Queued document: " << meta->file_path << "\n";
        }
    }
    return 0;
}
