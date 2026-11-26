#include "Sync.hpp"
#include "Platform.hpp"
#include "StringUtils.hpp"
#include <exception>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>

Sync::~Sync() {
    if (thread.joinable()) thread.join();
}

void Sync::start(const std::string& server) {
    std::lock_guard<std::mutex> lock(mutex);
    if (shared.state == SyncState::Checking || shared.state == SyncState::Copying) return;
    shared = SyncSnapshot{};
    if (server.empty()) {
        shared.state = SyncState::Error;
        shared.error = "Fill in the server address first";
        return;
    }
    shared.state = SyncState::Checking;
    if (thread.joinable()) thread.join();
    thread = std::thread(&Sync::worker, this, server);
}

bool Sync::busy() {
    std::lock_guard<std::mutex> lock(mutex);
    return shared.state == SyncState::Checking || shared.state == SyncState::Copying;
}

SyncSnapshot Sync::snapshot() {
    std::lock_guard<std::mutex> lock(mutex);
    return shared;
}

std::vector<std::filesystem::path> Sync::takeNewLyrics() {
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<std::filesystem::path> songs;
    songs.swap(newLyrics);
    return songs;
}

void Sync::fail(const std::string& error) {
    std::lock_guard<std::mutex> lock(mutex);
    shared.state = SyncState::Error;
    shared.error = error;
}

// One file to copy, in either direction.
struct Job {
    enum Kind { SendSong, SendLyrics, GetLyrics } kind;
    std::string name;                // file name, the same on both sides
    std::filesystem::path phoneFile; // where it is / will be on the phone
    std::filesystem::path song;      // the song on the phone it belongs to
};

static bool isType(const std::string& name, const char* extension) {
    std::string lower = toLower(name);
    std::string ext = extension;
    return lower.size() > ext.size() && lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0;
}

static std::string stemOf(const std::string& name) {
    return name.substr(0, name.size() - 4); // ".mp3" and ".lrc" are both 4 long
}

void Sync::worker(std::string server) {
    // --- 1. what does the PC have?
    std::string body;
    int status = platform::httpGet(server + "/library", {}, body, 30);
    if (status == 0) return fail("Can't reach the server. Is crimserver running?");
    if (status == 404) return fail("crimserver is too old, restart it on the PC");
    if (status != 200) return fail("Server error: " + body);

    std::set<std::string> pc;
    try {
        for (const nlohmann::json& entry : nlohmann::json::parse(body)) pc.insert(entry.value("name", ""));
    }
    catch (const std::exception&) {
        return fail("The server sent something strange");
    }

    // --- 2. what does the phone have?
    std::filesystem::path folder = platform::musicFolder();
    std::set<std::string> phone;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        std::string name = entry.path().filename().string();
        if (entry.is_regular_file(error) && name[0] != '.' && (isType(name, ".mp3") || isType(name, ".lrc"))) phone.insert(name);
    }

    // --- 3. decide what to copy
    std::vector<Job> jobs;
    for (const std::string& name : phone) {
        if (!isType(name, ".mp3")) continue;
        std::string lrc = stemOf(name) + ".lrc";
        bool phoneLrc = phone.count(lrc) != 0;
        bool pcLrc = pc.count(lrc) != 0;
        // (the song goes first, so the PC never has lyrics without their song)
        if (pc.count(name) == 0) jobs.push_back(Job{Job::SendSong, name, folder / name, folder / name});
        if (phoneLrc && !pcLrc) jobs.push_back(Job{Job::SendLyrics, lrc, folder / lrc, folder / name});
        if (!phoneLrc && pcLrc) jobs.push_back(Job{Job::GetLyrics, lrc, folder / lrc, folder / name});
    }

    {
        std::lock_guard<std::mutex> lock(mutex);
        shared.state = SyncState::Copying;
        shared.total = static_cast<int>(jobs.size());
    }

    // --- 4. copy, one file at a time
    for (const Job& job : jobs) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            shared.current = job.name;
        }
        bool ok = false;
        std::string answer;
        if (job.kind == Job::GetLyrics) {
            ok = platform::httpGet(server + "/file", { {"name", job.name} }, answer, 30) == 200;
            if (ok) {
                std::ofstream out(job.phoneFile, std::ios::binary);
                out.write(answer.data(), static_cast<std::streamsize>(answer.size()));
                ok = static_cast<bool>(out);
            }
        }
        else {
            // Songs can be big, so give them plenty of time over Wi-Fi.
            int timeout = job.kind == Job::SendSong ? 300 : 30;
            int code = platform::httpPostFile(server + "/upload", { {"name", job.name} }, job.phoneFile, answer, timeout);
            ok = code == 200 || code == 409; // 409 = it's there already, which is fine too
        }

        std::lock_guard<std::mutex> lock(mutex);
        shared.done++;
        if (!ok) shared.failed++;
        else if (job.kind == Job::SendSong) shared.songsSent++;
        else if (job.kind == Job::SendLyrics) shared.lyricsSent++;
        else {
            shared.lyricsReceived++;
            newLyrics.push_back(job.song);
        }
    }

    std::lock_guard<std::mutex> lock(mutex);
    shared.state = SyncState::Done;
    shared.current.clear();
}
