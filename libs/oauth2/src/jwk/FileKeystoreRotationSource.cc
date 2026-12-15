#include <fulla/oauth2/jwk/FileKeystoreRotationSource.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fulla::oauth2
{

namespace
{
std::string trimWhitespace(std::string s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.pop_back();
    return s;
}

bool readFileContents(const std::filesystem::path &path, std::string &out)
{
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open())
        return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}
}  // namespace

FileKeystoreRotationSource::FileKeystoreRotationSource(std::string keystoreDir)
    : keystoreDir_(std::move(keystoreDir))
{
}

std::optional<KeySetSnapshot> FileKeystoreRotationSource::fetchSnapshot(std::string &errorOut)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (keystoreDir_.empty() || !fs::exists(keystoreDir_, ec) || !fs::is_directory(keystoreDir_, ec))
    {
        errorOut = "Keystore directory does not exist: " + keystoreDir_;
        return std::nullopt;
    }

    const fs::path activePath = fs::path(keystoreDir_) / "active_kid";
    std::string activeKidRaw;
    if (!readFileContents(activePath, activeKidRaw))
    {
        errorOut = "Missing or unreadable active_kid file in " + keystoreDir_;
        return std::nullopt;
    }
    const std::string activeKid = trimWhitespace(activeKidRaw);
    if (activeKid.empty())
    {
        errorOut = "Empty active_kid in " + keystoreDir_;
        return std::nullopt;
    }

    std::vector<fs::path> pemFiles;
    for (const auto &entry : fs::directory_iterator(keystoreDir_, ec))
    {
        if (ec)
        {
            errorOut = "Failed iterating keystore directory: " + ec.message();
            return std::nullopt;
        }
        if (entry.is_regular_file(ec) && entry.path().extension() == ".pem")
            pemFiles.push_back(entry.path());
    }
    if (pemFiles.empty())
    {
        errorOut = "No .pem files found in keystore directory: " + keystoreDir_;
        return std::nullopt;
    }

    std::sort(pemFiles.begin(), pemFiles.end());

    KeySetSnapshot snap;
    snap.activeKid = activeKid;
    snap.fetchedAtEpoch = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch()
    )
                            .count();

    std::ostringstream digestBuf;
    digestBuf << activeKid << "\n";

    for (const auto &p : pemFiles)
    {
        const std::string kid = p.stem().string();
        std::string pem;
        if (!readFileContents(p, pem) || pem.empty())
        {
            errorOut = "Failed reading PEM file: " + p.string();
            return std::nullopt;
        }
        RotationKeyMaterial mat;
        mat.kid = kid;
        mat.pem = std::move(pem);
        mat.state = (kid == activeKid) ? KeyLifecycleState::Active : KeyLifecycleState::Published;
        digestBuf << kid << ":" << mat.pem.size() << ":" << mat.pem << "\n";
        snap.keys.push_back(std::move(mat));
    }

    const std::string currentDigest = digestBuf.str();
    if (generation_ == 0 || currentDigest != lastDigest_)
    {
        generation_++;
        lastDigest_ = currentDigest;
    }
    snap.generation = generation_;
    return snap;
}

}  // namespace fulla::oauth2
