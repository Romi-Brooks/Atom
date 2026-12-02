#include "LocalPlaylist.hpp"

#include <string_view>
#include <unordered_set>
#include <utility>

#include <Atom/Resources/Media/Audio/Resources/AudioDecoderRegistry.hpp>
#include <Atom/Core/Concurrency/JobSystem.hpp>
#include <Atom/Resources/Filesystem/Vfs.hpp>
#include <Atom/Core/Log/LogSystem.hpp>
#include <Atom/Resources/Media/Audio/AudioBackend.hpp>
#include <Atom/Core/Utilities/Utf8/Utf8.hpp>

namespace homeless {

namespace {

constexpr std::string player_id = "phone";

auto DiscoverTracks(const std::filesystem::path& directory) -> std::vector<LocalTrack> {
    auto& vfs = atom::fs::Vfs::GetInstance();
    auto& decoders = atom::audio::GetAudioDecoders();
    std::vector<LocalTrack> result;
    std::unordered_set<std::string> filenames;

    const auto append_tracks = [&](const std::string_view uri) {
        const auto path = atom::fs::AssetPath::Parse(uri);
        if (!path)
            return;

        std::vector<atom::fs::DirectoryEntry> entries;
        const auto listed = vfs.List(*path, entries);
        if (listed != atom::fs::Result::Success) {
            if (listed != atom::fs::Result::NotFound)
                LOG_WARNING(atom::log::audio::Music, atom::fs::ToError(listed, "List Homeless music", uri).Message());
            return;
        }

        const auto prefix = std::string{uri} + (path->IsRoot() ? "" : "/");
        const auto initial_count = result.size();
        for (const auto& entry : entries) {
            if (entry.info.type != atom::fs::EntryType::File)
                continue;
            const auto name = atom::PathFromUtf8(entry.name);
            const auto extension = atom::PathToUtf8(name.extension());
            if (extension.empty() || !decoders.Contains(extension) || !filenames.insert(entry.name).second)
                continue;

            LocalTrack track{.uri = prefix + entry.name, .title = atom::PathToUtf8(name.stem())};
            if (const auto separator = track.title.find(" - "); separator != std::string::npos) {
                track.artist = track.title.substr(0, separator);
                track.title.erase(0, separator + 3);
            }
            result.push_back(std::move(track));
        }
        LOG_INFO(atom::log::audio::Music, "Homeless music " + std::string{uri} + ": " +
                     std::to_string(result.size() - initial_count) + " playable file(s)");
    };

    append_tracks("res://Music");

    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec || vfs.MountNative("localmusic", 200, atom::PathToUtf8(directory)) != atom::fs::Result::Success) {
        LOG_WARNING(atom::log::audio::Music, "Cannot open the Homeless Music folder");
    } else {
        append_tracks("localmusic://");
    }
    return result;
}

} // namespace

LocalPlaylist::~LocalPlaylist() {
    scan_job_.Wait();
    audio_job_.Wait();
}

auto LocalPlaylist::Scan(const std::filesystem::path& directory) -> void {
    scan_job_ = atom::job::JobSystem::GetInstance().Schedule(
        "Homeless: scan music", [this, directory] { scanned_ = DiscoverTracks(directory); });
}

auto LocalPlaylist::Selected() const -> const LocalTrack* {
    return playable_count_ == 0 ? nullptr : &tracks_[desired_.index];
}

auto LocalPlaylist::Toggle() -> void {
    if (!Selected())
        return;
    desired_.play = !desired_.play;
    playing_ = false;
    ++revision_;
}

auto LocalPlaylist::Move(int direction) -> void {
    if (playable_count_ == 0)
        return;
    const auto original = desired_.index;
    do {
        desired_.index = direction < 0 ? (desired_.index == 0 ? tracks_.size() - 1 : desired_.index - 1)
                                       : (desired_.index + 1) % tracks_.size();
    } while (tracks_[desired_.index].unavailable);
    if (original != desired_.index) {
        playing_ = false;
        ++revision_;
    }
}

auto LocalPlaylist::SkipUnavailable() -> void {
    tracks_[desired_.index].unavailable = true;
    if (--playable_count_ != 0)
        Move(1);
    else
        desired_.play = false;
}

auto LocalPlaylist::StartPlaybackJob() -> void {
    in_flight_ = desired_;
    const auto revision = revision_.load();
    const auto uri = desired_.play ? tracks_[desired_.index].uri : std::string{};
    audio_job_ = atom::job::JobSystem::GetInstance().Schedule(
        "Homeless: music transport",
        [this, request = in_flight_, revision, uri] {
            playback_failed_ = false;
            playback_cancelled_ = revision != revision_.load();
            if (playback_cancelled_)
                return;
            if (loaded_ && *loaded_ != request.index) {
                (void)music_.Unload(player_id);
                loaded_.reset();
            }
            if (!request.play) {
                if (loaded_)
                    music_.Pause(player_id);
                return;
            }
            if (!loaded_) {
                if (!music_.Load(player_id, uri)) {
                    playback_failed_ = true;
                    return;
                }
                loaded_ = request.index;
            }
            playback_cancelled_ = revision != revision_.load();
            if (playback_cancelled_)
                return;
            if (music_.GetState(player_id) == atom::audio::AudioSourceState::Playing)
                music_.SetVolume(player_id, request.volume);
            else
                music_.Play(player_id, request.volume);
            playback_failed_ =
                music_.GetState(player_id) == atom::audio::AudioSourceState::Stopped && !music_.IsFinished(player_id);
        },
        atom::job::Priority::High);
}

auto LocalPlaylist::Update(float volume) -> void {
    desired_.volume = volume;
    if (scan_job_.IsValid() && scan_job_.IsComplete()) {
        scan_job_ = {};
        tracks_ = std::move(scanned_);
        playable_count_ = tracks_.size();
        applied_ = desired_;
    }
    if (audio_job_.IsValid()) {
        if (!audio_job_.IsComplete())
            return;
        audio_job_ = {};
        if (playback_cancelled_)
            applied_.reset();
        else
            applied_ = in_flight_;
        if (playback_failed_ && in_flight_.index == desired_.index)
            SkipUnavailable();
    }

    playing_ = false;
    if (!playable_count_)
        return;
    if (applied_ && applied_->index == desired_.index && applied_->play && desired_.play) {
        const auto state = music_.GetState(player_id);
        playing_ = state == atom::audio::AudioSourceState::Playing;
        if (state == atom::audio::AudioSourceState::Stopped && music_.IsFinished(player_id)) {
            Move(1);
            applied_.reset(); // At EOF, a one-track playlist starts the same track again.
        } else if (state == atom::audio::AudioSourceState::Stopped) {
            SkipUnavailable();
        }
    }
    if (playable_count_ && applied_ != desired_)
        StartPlaybackJob();
}

auto LocalPlaylist::Stop() -> void {
    desired_.play = false;
    ++revision_;
    std::vector<atom::job::JobHandle> dependencies;
    if (audio_job_.IsValid())
        dependencies.push_back(audio_job_);
    auto stop = atom::job::JobSystem::GetInstance().Schedule(
        "Homeless: stop local music",
        [this] {
            (void)music_.Unload(player_id);
            loaded_.reset();
            playback_failed_ = false;
            playback_cancelled_ = false;
        },
        atom::job::Priority::High, std::move(dependencies));
    if (stop.IsValid()) {
        audio_job_ = std::move(stop);
        in_flight_ = desired_;
    }
}

} // namespace homeless
