#include "packsource.h"
#include <windows.h>
#include <fstream>
#include <sstream>
#include <cstring>

namespace ShaderPack
{
    namespace
    {
        bool ReadFileBytes(const std::wstring& path, std::string& out)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f) return false;
            std::ostringstream ss;
            ss << f.rdbuf();
            out = ss.str();
            return true;
        }

        bool IsDir(const std::wstring& p)
        {
            DWORD a = GetFileAttributesW(p.c_str());
            return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
        }

        std::wstring Widen(const std::string& s)
        {
            int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
            std::wstring w(n, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
            return w;
        }

        // Minimal raw DEFLATE decoder (RFC 1951) for zip entries.
        class Inflater
        {
        public:
            Inflater(const uint8_t* src, size_t len) : m_src(src), m_len(len) {}

            bool Run(std::string& out, size_t expected)
            {
                out.clear();
                out.reserve(expected);
                int final = 0;
                do
                {
                    final = Bits(1);
                    int type = Bits(2);
                    if (m_bad) return false;
                    if (type == 0)
                    {
                        m_bitCount = 0;
                        if (m_pos + 4 > m_len) return false;
                        unsigned len = m_src[m_pos] | (m_src[m_pos + 1] << 8);
                        m_pos += 4;
                        if (m_pos + len > m_len) return false;
                        out.append((const char*)m_src + m_pos, len);
                        m_pos += len;
                    }
                    else if (type == 1 || type == 2)
                    {
                        Huff lit, dist;
                        if (type == 1) Fixed(lit, dist);
                        else if (!Dynamic(lit, dist)) return false;
                        if (!Block(out, lit, dist)) return false;
                    }
                    else return false;
                } while (!final);
                return !m_bad;
            }

        private:
            struct Huff { uint16_t count[16]{}; uint16_t symbol[320]{}; };

            int Bits(int n)
            {
                while (m_bitCount < n)
                {
                    if (m_pos >= m_len) { m_bad = true; return 0; }
                    m_bitBuf |= (uint32_t)m_src[m_pos++] << m_bitCount;
                    m_bitCount += 8;
                }
                int v = (int)(m_bitBuf & ((1u << n) - 1));
                m_bitBuf >>= n;
                m_bitCount -= n;
                return v;
            }

            static void Build(Huff& h, const uint8_t* lengths, int n)
            {
                memset(h.count, 0, sizeof(h.count));
                for (int i = 0; i < n; ++i) h.count[lengths[i]]++;
                h.count[0] = 0;
                uint16_t offs[16]{};
                for (int i = 1; i < 16; ++i) offs[i] = offs[i - 1] + h.count[i - 1];
                for (int i = 0; i < n; ++i)
                    if (lengths[i]) h.symbol[offs[lengths[i]]++] = (uint16_t)i;
            }

            int Decode(const Huff& h)
            {
                int code = 0, first = 0, index = 0;
                for (int len = 1; len < 16; ++len)
                {
                    code |= Bits(1);
                    int count = h.count[len];
                    if (code - count < first) return h.symbol[index + (code - first)];
                    index += count;
                    first += count;
                    first <<= 1;
                    code <<= 1;
                    if (m_bad) return -1;
                }
                m_bad = true;
                return -1;
            }

            void Fixed(Huff& lit, Huff& dist)
            {
                uint8_t l[288];
                for (int i = 0; i < 144; ++i) l[i] = 8;
                for (int i = 144; i < 256; ++i) l[i] = 9;
                for (int i = 256; i < 280; ++i) l[i] = 7;
                for (int i = 280; i < 288; ++i) l[i] = 8;
                Build(lit, l, 288);
                uint8_t d[30];
                for (int i = 0; i < 30; ++i) d[i] = 5;
                Build(dist, d, 30);
            }

            bool Dynamic(Huff& lit, Huff& dist)
            {
                static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                int nlen = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4;
                if (m_bad || nlen > 286 || ndist > 30) return false;
                uint8_t lengths[320]{};
                for (int i = 0; i < ncode; ++i) lengths[order[i]] = (uint8_t)Bits(3);
                Huff lencode;
                Build(lencode, lengths, 19);
                int index = 0;
                memset(lengths, 0, sizeof(lengths));
                while (index < nlen + ndist)
                {
                    int sym = Decode(lencode);
                    if (sym < 0) return false;
                    if (sym < 16) { lengths[index++] = (uint8_t)sym; continue; }
                    int len = 0, rep;
                    if (sym == 16)
                    {
                        if (index == 0) return false;
                        len = lengths[index - 1];
                        rep = 3 + Bits(2);
                    }
                    else if (sym == 17) rep = 3 + Bits(3);
                    else rep = 11 + Bits(7);
                    if (index + rep > nlen + ndist) return false;
                    while (rep--) lengths[index++] = (uint8_t)len;
                }
                Build(lit, lengths, nlen);
                Build(dist, lengths + nlen, ndist);
                return !m_bad;
            }

            bool Block(std::string& out, const Huff& lit, const Huff& dist)
            {
                static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
                static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
                static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
                static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
                for (;;)
                {
                    int sym = Decode(lit);
                    if (sym < 0) return false;
                    if (sym < 256) { out.push_back((char)sym); continue; }
                    if (sym == 256) return true;
                    sym -= 257;
                    if (sym >= 29) return false;
                    int len = lbase[sym] + Bits(lext[sym]);
                    int ds = Decode(dist);
                    if (ds < 0 || ds >= 30) return false;
                    size_t d = dbase[ds] + Bits(dext[ds]);
                    if (m_bad || d > out.size()) return false;
                    size_t from = out.size() - d;
                    for (int i = 0; i < len; ++i) out.push_back(out[from + i]);
                }
            }

            const uint8_t* m_src;
            size_t m_len, m_pos = 0;
            uint32_t m_bitBuf = 0;
            int m_bitCount = 0;
            bool m_bad = false;
        };

        uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
        uint32_t U32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
    }

    std::string ResolvePath(const std::string& includingFile, const std::string& target)
    {
        std::string joined;
        if (!target.empty() && target[0] == '/') joined = target.substr(1);
        else
        {
            size_t slash = includingFile.rfind('/');
            joined = (slash == std::string::npos ? std::string() : includingFile.substr(0, slash + 1)) + target;
        }
        std::vector<std::string> parts;
        size_t start = 0;
        while (start <= joined.size())
        {
            size_t end = joined.find('/', start);
            if (end == std::string::npos) end = joined.size();
            std::string part = joined.substr(start, end - start);
            if (part == "..") { if (!parts.empty()) parts.pop_back(); }
            else if (!part.empty() && part != ".") parts.push_back(part);
            start = end + 1;
        }
        std::string out;
        for (size_t i = 0; i < parts.size(); ++i) out += (i ? "/" : "") + parts[i];
        return out;
    }

    bool Source::OpenFolder(const std::wstring& path)
    {
        m_files.clear();
        std::wstring p = path;
        if (!p.empty() && p.back() != L'\\' && p.back() != L'/') p += L'\\';
        if (IsDir(p + L"shaders")) p += L"shaders\\";
        if (!IsDir(p)) { m_error = "pack folder not found"; return false; }
        m_folder = p;
        return true;
    }

    bool Source::OpenZip(const std::wstring& path)
    {
        m_folder.clear();
        m_files.clear();
        std::string zip;
        if (!ReadFileBytes(path, zip)) { m_error = "cannot read zip"; return false; }
        const uint8_t* z = (const uint8_t*)zip.data();
        size_t n = zip.size();
        if (n < 22) { m_error = "not a zip"; return false; }
        size_t eocd = std::string::npos;
        for (size_t i = n - 22 + 1; i-- > 0 && n - i <= 22 + 65535;)
            if (U32(z + i) == 0x06054b50) { eocd = i; break; }
        if (eocd == std::string::npos) { m_error = "zip directory not found"; return false; }
        uint32_t count = U16(z + eocd + 10), cdOff = U32(z + eocd + 16);

        // Find the "shaders/" root (packs are sometimes zipped with their own top folder).
        std::string prefix;
        bool havePrefix = false;
        struct Entry { std::string name; uint32_t method, csize, usize, local; };
        std::vector<Entry> entries;
        size_t p = cdOff;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (p + 46 > n || U32(z + p) != 0x02014b50) { m_error = "bad zip directory"; return false; }
            Entry e;
            e.method = U16(z + p + 10);
            e.csize = U32(z + p + 20);
            e.usize = U32(z + p + 24);
            uint32_t nameLen = U16(z + p + 28), extra = U16(z + p + 30), comment = U16(z + p + 32);
            e.local = U32(z + p + 42);
            e.name.assign((const char*)z + p + 46, nameLen);
            for (char& c : e.name) if (c == '\\') c = '/';
            p += 46 + nameLen + extra + comment;
            size_t at = e.name.find("shaders/");
            if (at != std::string::npos && (at == 0 || e.name[at - 1] == '/'))
            {
                std::string pre = e.name.substr(0, at + 8);
                if (!havePrefix || pre.size() < prefix.size()) prefix = pre, havePrefix = true;
            }
            entries.push_back(std::move(e));
        }
        if (!havePrefix) { m_error = "no shaders/ folder in the zip"; return false; }
        for (const Entry& e : entries)
        {
            if (e.name.size() <= prefix.size() || e.name.compare(0, prefix.size(), prefix) != 0 || e.name.back() == '/') continue;
            if (e.local + 30 > n) continue;
            size_t data = e.local + 30 + U16(z + e.local + 26) + U16(z + e.local + 28);
            if (data + e.csize > n) continue;
            std::string content;
            if (e.method == 0) content.assign((const char*)z + data, e.csize);
            else if (e.method == 8)
            {
                Inflater inf(z + data, e.csize);
                if (!inf.Run(content, e.usize)) continue;
            }
            else continue;
            m_files[e.name.substr(prefix.size())] = std::move(content);
        }
        if (m_files.empty()) { m_error = "empty pack"; return false; }
        return true;
    }

    bool Source::Read(const std::string& path, std::string& out) const
    {
        if (!m_folder.empty())
        {
            std::wstring w = m_folder + Widen(path);
            for (wchar_t& c : w) if (c == L'/') c = L'\\';
            return ReadFileBytes(w, out);
        }
        auto it = m_files.find(path);
        if (it == m_files.end()) return false;
        out = it->second;
        return true;
    }

    std::vector<std::string> Source::List() const
    {
        std::vector<std::string> out;
        if (m_folder.empty())
        {
            for (const auto& [name, data] : m_files) out.push_back(name);
            return out;
        }
        std::vector<std::wstring> dirs = {L""};
        while (!dirs.empty())
        {
            std::wstring rel = dirs.back();
            dirs.pop_back();
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((m_folder + rel + L"*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do
            {
                std::wstring n = fd.cFileName;
                if (n == L"." || n == L"..") continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) dirs.push_back(rel + n + L"\\");
                else
                {
                    std::wstring full = rel + n;
                    int len = WideCharToMultiByte(CP_UTF8, 0, full.c_str(), (int)full.size(), nullptr, 0, nullptr, nullptr);
                    std::string s(len, char(0));
                    WideCharToMultiByte(CP_UTF8, 0, full.c_str(), (int)full.size(), s.data(), len, nullptr, nullptr);
                    for (char& ch : s) if (ch == '\\') ch = '/';
                    out.push_back(s);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        return out;
    }

    bool Source::Exists(const std::string& path) const
    {
        if (!m_folder.empty())
        {
            std::wstring w = m_folder + Widen(path);
            for (wchar_t& c : w) if (c == L'/') c = L'\\';
            DWORD a = GetFileAttributesW(w.c_str());
            return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
        }
        return m_files.count(path) != 0;
    }
}
