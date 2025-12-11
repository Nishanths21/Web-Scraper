// Minimal Chrome DevTools Protocol (CDP) network capture client
// Captures network events via DevTools WebSocket and returns PDF resource URLs.
#pragma once

#include <string>
#include <vector>

// Capture PDFs loaded in network when navigating to `url` using a Chrome instance
// launched with remote debugging on `remote_debug_port`.
// Returns a list of discovered PDF URLs (may be empty).
std::vector<std::string> captureNetworkPDFs(const std::string& url, int remote_debug_port = 9222, int timeoutSeconds = 10);
