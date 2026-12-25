// Java shader pack files (OptiFine / Iris format): a folder or a .zip whose "shaders/" directory holds the
// programs. Paths are pack-relative with forward slashes, e.g. "world0/composite.fsh", "lib/common.glsl".
#pragma once
#include <string>
#include <vector>
#include <unordered_map>

namespace ShaderPack
{
    class Source
    {
    public:
        // Folder containing "shaders\", or the "shaders" folder itself.
        bool OpenFolder(const std::wstring& path);
        // Zip archive (stored or deflate); the "shaders/" root may be nested one folder deep.
        bool OpenZip(const std::wstring& path);

        bool Read(const std::string& path, std::string& out) const;
        bool Exists(const std::string& path) const;
        std::vector<std::string> List() const; // every file, pack-relative
        const std::string& Error() const { return m_error; }

    private:
        std::wstring m_folder;                                  // folder mode: ...\shaders\ (with slash)
        std::unordered_map<std::string, std::string> m_files;   // zip mode: path below shaders/ -> data
        std::string m_error;
    };

    // "/lib/x.glsl" (pack root) or "x.glsl" relative to the including file's folder; resolves "." and "..".
    std::string ResolvePath(const std::string& includingFile, const std::string& target);
}
