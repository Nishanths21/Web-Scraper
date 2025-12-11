#include <iostream>
#include <fstream>
#include <regex>
#include <string>
#include <vector>
#include <windows.h>
#include <winhttp.h>
#include <shlwapi.h>
#include "cdp_client.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "shlwapi.lib")

std::string getFileName(const std::string& url) {
    size_t pos = url.find_last_of("/\\?#");
    if (pos != std::string::npos) {
        std::string filename = url.substr(pos + 1);
        // Remove query parameters and anchors
        size_t qpos = filename.find('?');
        if (qpos != std::string::npos) filename = filename.substr(0, qpos);
        size_t hpos = filename.find('#');
        if (hpos != std::string::npos) filename = filename.substr(0, hpos);
        
        if (!filename.empty() && filename != "/") return filename;
    }
    return "document.pdf";
}

// Convert string to wide string
std::wstring stringToWide(const std::string& str) {
    int size_needed = MultiByteToWideChar(CP_UTF8, 0, &str[0], (int)str.size(), NULL, 0);
    std::wstring wstr(size_needed, 0);
    MultiByteToWideChar(CP_UTF8, 0, &str[0], (int)str.size(), &wstr[0], size_needed);
    return wstr;
}

// Convert wide string to string
std::string wideToString(const std::wstring& wstr) {
    int size_needed = WideCharToMultiByte(CP_UTF8, 0, &wstr[0], (int)wstr.size(), NULL, 0, NULL, NULL);
    std::string str(size_needed, 0);
    WideCharToMultiByte(CP_UTF8, 0, &wstr[0], (int)wstr.size(), &str[0], size_needed, NULL, NULL);
    return str;
}

// Parse URL into components
bool parseURL(const std::string& url, std::string& hostname, std::string& path, int& port, bool& secure) {
    std::regex url_regex("(https?)://([^:/]+)(:([0-9]+))?(/[^#]*)?");
    std::smatch match;
    
    if (!std::regex_match(url, match, url_regex)) {
        std::cerr << "Invalid URL format: " << url << std::endl;
        return false;
    }
    
    std::string scheme = match[1];
    hostname = match[2];
    port = match[4].matched ? std::stoi(match[4]) : (scheme == "https" ? 443 : 80);
    path = match[5].matched ? match[5].str() : "/";
    secure = (scheme == "https");
    
    return true;
}

// Check if content is PDF by magic bytes
bool isPDFContent(const std::vector<char>& buffer) {
    if (buffer.size() < 5) return false;
    return buffer[0] == '%' && buffer[1] == 'P' && buffer[2] == 'D' && buffer[3] == 'F';
}

// Extract PDF links from HTML using multiple patterns
std::vector<std::string> extractPDFLinks(const std::string& htmlContent, const std::string& baseUrl) {
    std::vector<std::string> pdfLinks;
    
    // Pattern 1: Direct href links
    std::regex pattern1("href\\s*=\\s*['\"]([^'\"]*\\.pdf[^'\"]*)['\"]", std::regex::icase);
    
    // Pattern 2: data attributes
    std::regex pattern2("data-\\w+\\s*=\\s*['\"]([^'\"]*\\.pdf[^'\"]*)['\"]", std::regex::icase);
    
    // Pattern 3: src attributes (for embedded content)
    std::regex pattern3("src\\s*=\\s*['\"]([^'\"]*\\.pdf[^'\"]*)['\"]", std::regex::icase);
    
    // Pattern 4: URLs in text with /pdf
    std::regex pattern4("(?:https?://[^\\s<>\"']+\\.pdf)", std::regex::icase);
    
    // Pattern 5: Links that might convert to PDF
    std::regex pattern5("href\\s*=\\s*['\"]([^'\"]*(?:download|export|pdf|document)[^'\"]*)['\"]", std::regex::icase);
    
    auto searchAndAdd = [&](const std::regex& pattern, int captureGroup = 1) {
        std::smatch match;
        std::string temp = htmlContent;
        auto searchStart = temp.cbegin();
        
        while (std::regex_search(searchStart, temp.cend(), match, pattern)) {
            std::string link = match[captureGroup];
            
            // Only add PDF files
            if (link.find(".pdf") != std::string::npos || match.size() > 1) {
                pdfLinks.push_back(link);
            }
            searchStart = match.suffix().first;
        }
    };
    
    searchAndAdd(pattern1);
    searchAndAdd(pattern2);
    searchAndAdd(pattern3);
    searchAndAdd(pattern4, 0);
    searchAndAdd(pattern5);
    
    // Remove duplicates
    std::sort(pdfLinks.begin(), pdfLinks.end());
    pdfLinks.erase(std::unique(pdfLinks.begin(), pdfLinks.end()), pdfLinks.end());
    
    return pdfLinks;
}

// Fetch content from URL with comprehensive error handling
bool fetchContent(const std::string& url, std::vector<char>& buffer, std::string& contentType) {
    std::string hostname, path;
    int port;
    bool secure;
    
    if (!parseURL(url, hostname, path, port, secure)) {
        return false;
    }
    
    std::wstring hHostname = stringToWide(hostname);
    std::wstring hPath = stringToWide(path);
    
    HINTERNET hSession = WinHttpOpen(
        L"PdfScraper/2.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    
    if (!hSession) {
        std::cerr << "Error: WinHttpOpen failed" << std::endl;
        return false;
    }
    
    HINTERNET hConnect = WinHttpConnect(
        hSession,
        hHostname.c_str(),
        port,
        0);
    
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return false;
    }
    
    DWORD dwOpenRequestFlags = secure ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        L"GET",
        hPath.c_str(),
        NULL,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        dwOpenRequestFlags);
    
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }
    
    // Disable SSL verification
    DWORD dwFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &dwFlags, sizeof(dwFlags));
    
    // Add comprehensive headers
    WinHttpAddRequestHeaders(hRequest, 
        L"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36", 
        (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    WinHttpAddRequestHeaders(hRequest, 
        L"Accept: text/html,application/xhtml+xml,application/xml;q=0.9,application/pdf,image/webp,*/*;q=0.8", 
        (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    WinHttpAddRequestHeaders(hRequest, L"Accept-Language: en-US,en;q=0.9", (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    WinHttpAddRequestHeaders(hRequest, L"Accept-Encoding: gzip, deflate", (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    WinHttpAddRequestHeaders(hRequest, L"DNT: 1", (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    WinHttpAddRequestHeaders(hRequest, L"Connection: keep-alive", (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    WinHttpAddRequestHeaders(hRequest, L"Upgrade-Insecure-Requests: 1", (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    
    // Enable redirect handling
    DWORD dwPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &dwPolicy, sizeof(dwPolicy));
    
    // Send request
    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }
    
    // Receive response
    if (!WinHttpReceiveResponse(hRequest, NULL)) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }
    
    // Get status code
    DWORD dwStatusCode = 0;
    DWORD dwStatusCodeSize = sizeof(dwStatusCode);
    WinHttpQueryHeaders(
        hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &dwStatusCode,
        &dwStatusCodeSize,
        WINHTTP_NO_HEADER_INDEX);
    
    if (dwStatusCode < 200 || dwStatusCode >= 400) {
        std::cerr << "  ✗ HTTP Error " << dwStatusCode << std::endl;
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }
    
    // Get Content-Type
    wchar_t szContentType[256] = {0};
    DWORD dwSize = sizeof(szContentType);
    WinHttpQueryHeaders(
        hRequest,
        WINHTTP_QUERY_CONTENT_TYPE,
        WINHTTP_HEADER_NAME_BY_INDEX,
        szContentType,
        &dwSize,
        WINHTTP_NO_HEADER_INDEX);
    contentType = wideToString(szContentType);
    
    // Read response body
    DWORD dwRead = 0;
    const int BUFFER_SIZE = 8192;
    char szBuffer[BUFFER_SIZE];
    
    while (WinHttpReadData(hRequest, szBuffer, BUFFER_SIZE, &dwRead) && dwRead > 0) {
        buffer.insert(buffer.end(), szBuffer, szBuffer + dwRead);
    }
    
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return true;
}

// Download PDF to file
bool savePDFToFile(const std::string& filename, const std::vector<char>& buffer) {
    std::ofstream outFile(filename, std::ios::binary);
    if (!outFile.is_open()) {
        std::cerr << "  ✗ Could not create file: " << filename << std::endl;
        return false;
    }
    
    outFile.write(buffer.data(), buffer.size());
    outFile.close();
    std::cout << "  ✓ Downloaded: " << filename << " (" << buffer.size() << " bytes)" << std::endl;
    return true;
}

// Ask user for confirmation
bool askConfirmation() {
    std::string response;
    std::cout << "  Download? (y/n): ";
    std::getline(std::cin, response);
    return response == "y" || response == "Y" || response == "yes" || response == "YES";
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cout << "PDF Web Scraper v2.0 - Enhanced Edition" << std::endl;
        std::cout << "Usage: scraper.exe <URL_or_File>" << std::endl;
        std::cout << "\nFeatures:" << std::endl;
        std::cout << "  • Handles static and dynamic PDFs" << std::endl;
        std::cout << "  • Extracts PDFs from HTML pages" << std::endl;
        std::cout << "  • Downloads both direct PDFs and converted content" << std::endl;
        std::cout << "  • Interactive confirmation for each file" << std::endl;
        std::cout << "\nExamples:" << std::endl;
        std::cout << "  scraper.exe https://example.com" << std::endl;
        std::cout << "  scraper.exe document.html" << std::endl;
        return 1;
    }
    
    std::string targetUrl = argv[1];
    std::cout << "\nPDF Web Scraper v2.0" << std::endl;
    std::cout << std::string(60, '=') << std::endl;
    std::cout << "Target: " << targetUrl << std::endl;
    std::cout << std::string(60, '=') << std::endl;
    
    std::string htmlContent;
    
    // Check if it's a file
    std::ifstream fileTest(targetUrl);
    if (fileTest.good()) {
        fileTest.close();
        std::cout << "\n[FILE] Reading from: " << targetUrl << std::endl;
        std::ifstream file(targetUrl);
        htmlContent = std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        file.close();
        std::cout << "  ✓ Loaded " << htmlContent.size() << " bytes\n" << std::endl;
    } else {
        // Fetch from URL
        // Check if it's a remote URL (http/https); skip CDP for others
        bool isRemoteUrl = (targetUrl.find("http://") == 0 || targetUrl.find("https://") == 0);
        std::vector<std::string> networkPdfs;
        
        if (isRemoteUrl) {
            // Attempt to capture network requests via DevTools Protocol (CDP)
            std::cout << "\n[URL] Capturing network via DevTools (background Chrome) ..." << std::endl;
            try {
                networkPdfs = captureNetworkPDFs(targetUrl, 9222, 20);  // 20-second timeout for dynamic loads
            } catch (...) {
                networkPdfs.clear();
            }
        }

        if (!networkPdfs.empty()) {
                std::cout << "\n[FOUND in Network] " << networkPdfs.size() << " PDF(s) found:\n" << std::endl;
                int downloadCount = 0; int attempted = 0;
                for (size_t i=0;i<networkPdfs.size();++i) {
                    std::string pdfUrl = networkPdfs[i];
                    std::cout << "[" << (i+1) << "/" << networkPdfs.size() << "] " << pdfUrl << std::endl;
                    if (askConfirmation()) {
                        attempted++;
                        std::vector<char> pdfBuffer;
                        std::string contentType;
                        if (fetchContent(pdfUrl, pdfBuffer, contentType)) {
                            std::string filename = getFileName(pdfUrl);
                            if (filename == "document.pdf" || filename.find(".pdf") == std::string::npos) filename = "network_pdf_" + std::to_string(i+1) + ".pdf";
                            if (savePDFToFile(filename, pdfBuffer)) downloadCount++;
                        } else {
                            std::cerr << "  ✗ Failed to download" << std::endl;
                        }
                    } else {
                        std::cout << "  Skipped" << std::endl;
                    }
                    std::cout << std::endl;
                }
                std::cout << std::string(60, '=') << std::endl;
                std::cout << "Results: " << downloadCount << "/" << attempted << " successful" << std::endl;
                std::cout << std::string(60, '=') << std::endl;
                return 0;
            }

            // If CDP did not find PDFs, fall back to regular HTTP fetch and HTML parsing
            std::cout << "\n[URL] No PDFs captured via DevTools; fetching page content..." << std::endl;
            std::vector<char> buffer;
            std::string contentType;

            if (!fetchContent(targetUrl, buffer, contentType)) {
                std::cerr << "\nFailed to fetch URL" << std::endl;
                return 1;
            }

            std::cout << "  ✓ Fetched " << buffer.size() << " bytes" << std::endl;
            std::cout << "  ✓ Content-Type: " << (contentType.empty() ? "application/octet-stream" : contentType) << std::endl;

            // Check if the fetched content is already a PDF
            if (isPDFContent(buffer)) {
                std::cout << "\n[PDF] Direct PDF file detected!" << std::endl;
                if (askConfirmation()) {
                    std::string filename = getFileName(targetUrl);
                    if (filename == "document.pdf") filename = "download.pdf";
                    savePDFToFile(filename, buffer);
                } else {
                    std::cout << "  Skipped" << std::endl;
                }
                std::cout << "\n" << std::string(60, '=') << std::endl;
                std::cout << "Download complete" << std::endl;
                return 0;
            }

            htmlContent.assign(buffer.begin(), buffer.end());
    }
    
    // Extract PDF links from HTML
    std::vector<std::string> pdfLinks = extractPDFLinks(htmlContent, targetUrl);
    
    if (pdfLinks.empty()) {
        std::cout << "\n[RESULT] No PDF links found in the content" << std::endl;
        std::cout << std::string(60, '=') << std::endl;
        return 0;
    }
    
    std::cout << "\n[FOUND] " << pdfLinks.size() << " PDF link(s):\n" << std::endl;
    
    int downloadCount = 0;
    int totalAttempted = 0;
    
    for (size_t i = 0; i < pdfLinks.size(); i++) {
        std::string pdfUrl = pdfLinks[i];
        std::cout << "[" << (i + 1) << "/" << pdfLinks.size() << "] " << pdfUrl << std::endl;
        
        if (askConfirmation()) {
            totalAttempted++;
            std::vector<char> pdfBuffer;
            std::string contentType;
            
            if (fetchContent(pdfUrl, pdfBuffer, contentType)) {
                if (pdfBuffer.size() > 0) {
                    std::string filename = getFileName(pdfUrl);
                    if (filename == "document.pdf" || filename.find(".pdf") == std::string::npos) {
                        filename = "document_" + std::to_string(i + 1) + ".pdf";
                    }
                    if (savePDFToFile(filename, pdfBuffer)) {
                        downloadCount++;
                    }
                } else {
                    std::cerr << "  ✗ Empty response" << std::endl;
                }
            } else {
                std::cerr << "  ✗ Failed to download" << std::endl;
            }
        } else {
            std::cout << "  Skipped" << std::endl;
        }
        std::cout << std::endl;
    }
    
    std::cout << std::string(60, '=') << std::endl;
    std::cout << "Results: " << downloadCount << "/" << totalAttempted << " successful" << std::endl;
    if (pdfLinks.size() > totalAttempted) {
        std::cout << "         " << (pdfLinks.size() - totalAttempted) << " skipped" << std::endl;
    }
    std::cout << std::string(60, '=') << std::endl;
    
    return 0;
}