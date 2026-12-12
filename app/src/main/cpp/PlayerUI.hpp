#pragma once

#include "AudioEngine.hpp"
#include "KiraThorneUI_Android.h"
#include "KiraThorneUI_Icons.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <random>
#include <sstream>
#include <unordered_set>

namespace WorickBPlayer {
using Color = KTUI::Color;

enum class RepeatMode : int {
    Off = 0,
    Folder = 1,
    Single = 2
};

struct MediaEntry {
    fs::path path;
    std::string name;
    bool isVideo = false;
};

class PlayerApp {
public:
    AudioEngine engine;
    fs::path rootLimit = "/storage/emulated/0";
    fs::path currentDir = "/storage/emulated/0";
    fs::path playingDir;
    std::vector<fs::path> subDirs;
    std::vector<MediaEntry> mediaFiles;
    std::vector<MediaEntry> activeQueue;
    int currentQueueIdx = -1;

    std::vector<std::string> bookmarks;
    bool shuffleEnabled = false;
    bool ignoreAudioFocus = true;
    bool wasDraggingSeek = false;
    float pendingSeekSec = 0.0f;
    std::function<void(bool)> onIgnoreFocusChanged;
    RepeatMode repeatMode = RepeatMode::Folder;
    int speedIdx = 1;
    int sleepMinutesIdx = 0;
    uint64_t sleepDeadlineMs = 0;

    bool sideMenuOpen = false;
    bool menuOpenedThisFrame = false;
    uint64_t lastMenuToggleMs = 0;

    bool CanToggleSideMenu() noexcept {
        using namespace std::chrono;
        uint64_t now = static_cast<uint64_t>(
            duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count()
        );
        if (now - lastMenuToggleMs < 220ULL) return false;
        lastMenuToggleMs = now;
        return true;
    }
    bool dirChangedThisFrame = false;
    bool needsStoragePermission = false;
    std::string configFilePath;
    std::string appVersion = "1.0.0";
    std::string updateStatusText = "Toque para checar";
    std::string latestReleaseUrl = std::string("https://github.com") + "/worick-b/Audio-Player/releases";
    bool checkingUpdate = false;
    bool updateAvailable = false;

    std::function<void()> onRequestStoragePermission;
    std::function<void(const std::string&)> onOpenUrl;
    std::function<void(const std::string&)> onCheckUpdate;
    std::function<void()> onSaveConfig;
    std::function<void()> onSyncNotification;

    static std::string ToLowerStr(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    static std::string FormatTimeSec(double sec) {
        int total = std::max(0, static_cast<int>(std::floor(sec)));
        int h = total / 3600;
        int m = (total % 3600) / 60;
        int s = total % 60;
        std::array<char, 32> buf{};
        if (h > 0) std::snprintf(buf.data(), buf.size(), "%d:%02d:%02d", h, m, s);
        else std::snprintf(buf.data(), buf.size(), "%02d:%02d", m, s);
        return std::string(buf.data());
    }

    static bool IsSupportedMedia(const fs::path& p, bool& outIsVideo) {
        static const std::unordered_set<std::string> kAudioExts = {
            ".mp3", ".flac", ".ogg", ".opus", ".wav", ".m4a", ".aac", ".wma", ".oga", ".mka"
        };
        static const std::unordered_set<std::string> kVideoExts = {
            ".mp4", ".mkv", ".webm", ".avi", ".mov", ".m4v", ".ts", ".flv", ".3gp"
        };
        std::string ext = ToLowerStr(p.extension().string());
        if (kAudioExts.find(ext) != kAudioExts.end()) { outIsVideo = false; return true; }
        if (kVideoExts.find(ext) != kVideoExts.end()) { outIsVideo = true; return true; }
        return false;
    }

    void RefreshDirectory() {
        dirChangedThisFrame = true;
        subDirs.clear();
        mediaFiles.clear();
        std::error_code ec;
        if (!fs::exists(currentDir, ec) || !fs::is_directory(currentDir, ec)) {
            currentDir = rootLimit;
        }
        for (const auto& entry : fs::directory_iterator(currentDir, fs::directory_options::skip_permission_denied, ec)) {
            std::string fn = entry.path().filename().string();
            if (fn.empty() || fn.front() == '.') continue;
            if (entry.is_directory(ec)) {
                subDirs.push_back(entry.path());
            } else if (entry.is_regular_file(ec)) {
                bool isVid = false;
                if (IsSupportedMedia(entry.path(), isVid)) {
                    mediaFiles.push_back(MediaEntry{entry.path(), fn, isVid});
                }
            }
        }
        std::sort(subDirs.begin(), subDirs.end());
        std::sort(mediaFiles.begin(), mediaFiles.end(), [](const MediaEntry& a, const MediaEntry& b) {
            return a.name < b.name;
        });
    }

    void PlayFromCurrentFolder(int indexInFolder) {
        if (indexInFolder < 0 || indexInFolder >= static_cast<int>(mediaFiles.size())) return;
        playingDir = currentDir;
        activeQueue = mediaFiles;
        currentQueueIdx = indexInFolder;
        PlayQueueIndex(currentQueueIdx);
    }

    void PlayQueueIndex(int idx) {
        if (idx < 0 || idx >= static_cast<int>(activeQueue.size())) return;
        currentQueueIdx = idx;
        if (engine.LoadAndPlay(activeQueue.at(static_cast<size_t>(idx)).path)) {
            if (onSyncNotification) onSyncNotification();
        }
    }

    void PlayNext(bool autoAdvance = false) {
        if (activeQueue.empty()) return;
        if (autoAdvance && repeatMode == RepeatMode::Single) {
            PlayQueueIndex(currentQueueIdx);
            return;
        }
        int sz = static_cast<int>(activeQueue.size());
        if (shuffleEnabled && sz > 1) {
            static std::mt19937 rng(std::random_device{}());
            std::uniform_int_distribution<int> dist(0, sz - 1);
            int next = dist(rng);
            if (next == currentQueueIdx) next = (next + 1) % sz;
            PlayQueueIndex(next);
            return;
        }
        int next = currentQueueIdx + 1;
        if (next >= sz) {
            if (repeatMode == RepeatMode::Folder || !autoAdvance) next = 0;
            else return;
        }
        PlayQueueIndex(next);
    }

    void PlayPrevious() {
        if (activeQueue.empty()) return;
        if (engine.positionSec.load() > 4.0) {
            engine.SeekTo(0.0);
            if (onSyncNotification) onSyncNotification();
            return;
        }
        int sz = static_cast<int>(activeQueue.size());
        int prev = (currentQueueIdx - 1 + sz) % sz;
        PlayQueueIndex(prev);
    }

    bool IsCurrentDirBookmarked() const {
        std::string cur = currentDir.string();
        return std::find(bookmarks.begin(), bookmarks.end(), cur) != bookmarks.end();
    }

    void ToggleCurrentBookmark() {
        std::string cur = currentDir.string();
        auto it = std::find(bookmarks.begin(), bookmarks.end(), cur);
        if (it != bookmarks.end()) bookmarks.erase(it);
        else bookmarks.push_back(cur);
        if (onSaveConfig) onSaveConfig();
    }

    void RenderHeader(KTUI::Context& ctx) {
        if (auto p = ctx.Panel()) {
            std::string title = std::string(KTUI_Icons::Headphones) + "  Worick B. Audio Player";
            ctx.AlignText().TextColored(ctx.style.accent, title, true);
            ctx.SameLineRight(94);
            bool isFav = IsCurrentDirBookmarked();
            Color favBg = isFav ? ctx.style.toggleActive : ctx.style.secondaryBtn;
            if (ctx.Button(std::string(KTUI_Icons::Star), 42, 34, favBg, ctx.style.secondaryBtnHover)) {
                ToggleCurrentBookmark();
                ctx.Toast(isFav ? "Removida dos favoritos" : "Pasta favoritada!", ctx.style.accent, 1800);
            }
            ctx.SameLineRight(46);
            if (ctx.Button(std::string(KTUI_Icons::Menu), 46, 34, ctx.style.secondaryBtn, ctx.style.secondaryBtnHover)) {
                if (CanToggleSideMenu()) {
                    sideMenuOpen = !sideMenuOpen;
                    menuOpenedThisFrame = sideMenuOpen;
                }
            }

            fs::path lim = rootLimit.lexically_normal();
            fs::path cur = currentDir.lexically_normal();
            bool atRoot = (cur == lim) || cur.empty();
            std::string folderName = atRoot ? "Armazenamento Interno" : cur.filename().string();
            std::string loc = std::string(KTUI_Icons::Folder) + "  " + folderName;
            ctx.AlignText().TextColored(ctx.style.text, loc, true);

            if (!atRoot && cur.has_parent_path()) {
                ctx.SameLineRight(96);
                std::string backBtn = std::string(KTUI_Icons::ChevronLeft) + " Voltar";
                if (ctx.Button(backBtn, 96, 32, ctx.style.secondaryBtn, ctx.style.secondaryBtnHover)) {
                    fs::path parent = cur.parent_path().lexically_normal();
                    std::string limStr = lim.string();
                    std::string parStr = parent.string();
                    bool insideRoot = (parStr.rfind(limStr, 0) == 0);
                    currentDir = insideRoot ? parent : lim;
                    RefreshDirectory();
                    if (onSaveConfig) onSaveConfig();
                }
            }
        }
    }

    void RenderFolderList(KTUI::Context& ctx) {
        int playerReserveDp = engine.hasTrack.load() ? 168 : 20;
        int safeBottomDp = (ctx.dpiScale > 0.0f) ? static_cast<int>(ctx.safeAreaBottom / ctx.dpiScale) : 0;
        int listH = std::max(140, ctx.GetLogicalHeight() - 155 - playerReserveDp - safeBottomDp);

        if (auto c = ctx.Child("folder_browser", -1, listH, true)) {
            if (dirChangedThisFrame) {
                return;
            }
            if (subDirs.empty() && mediaFiles.empty()) {
                ctx.TextColored(ctx.style.textDim, "Nenhuma pasta ou mídia suportada aqui.");
                return;
            }
            int rowStepDp = 42 + ctx.style.itemSpacingY;
            auto isRowVisible = [&](int) -> bool {
                int yPx = ctx.GetCursorY();
                int hPx = static_cast<int>(std::round(42 * ctx.dpiScale));
                int maxPx = static_cast<int>(std::round((listH + 180) * ctx.dpiScale));
                return (yPx + hPx >= -hPx) && (yPx <= maxPx);
            };

            int rowIdx = 0;
            for (size_t i = 0; i < subDirs.size(); ++i, ++rowIdx) {
                if (!isRowVisible(rowIdx)) {
                    ctx.Spacing(rowStepDp);
                    continue;
                }
                auto idScope = ctx.ID(static_cast<int>(i));
                std::string lbl = std::string(KTUI_Icons::Folder) + "  " + subDirs.at(i).filename().string();
                if (ctx.SelectableRow(lbl, "Pasta", false, 42)) {
                    currentDir = subDirs.at(i);
                    RefreshDirectory();
                    if (onSaveConfig) onSaveConfig();
                }
            }
            for (size_t i = 0; i < mediaFiles.size(); ++i, ++rowIdx) {
                if (!isRowVisible(rowIdx)) {
                    ctx.Spacing(rowStepDp);
                    continue;
                }
                auto idScope = ctx.ID(static_cast<int>(10000 + i));
                const auto& item = mediaFiles.at(i);
                bool isCurrent = engine.hasTrack.load() && (playingDir == currentDir) && (currentQueueIdx == static_cast<int>(i));
                std::string icon = item.isVideo ? std::string(KTUI_Icons::Film) : std::string(KTUI_Icons::Music4);
                std::string lbl = icon + "  " + item.name;
                std::string hint = isCurrent ? (engine.isPlaying.load() ? "Tocando" : "Pausado") : (item.isVideo ? "Áudio Vídeo" : "");
                if (ctx.SelectableRow(lbl, hint, isCurrent, 42)) {
                    PlayFromCurrentFolder(static_cast<int>(i));
                }
            }
        }
    }

    void RenderNowPlayingBar(KTUI::Context& ctx) {
        if (!engine.hasTrack.load()) return;

        if (auto p = ctx.Panel()) {
            TrackMetadata meta = engine.GetMetadataSnapshot();
            ctx.TextColored(ctx.style.accent, meta.title, true);

            double pos = engine.positionSec.load();
            double dur = engine.durationSec.load();
            std::string timeStr = FormatTimeSec(pos) + " / " + FormatTimeSec(dur);
            ctx.TextSmall(meta.artist, ctx.style.textDim);
            ctx.SameLineRight(115);
            ctx.TextSmall(timeStr, ctx.style.text, true);

            float seekPos = wasDraggingSeek ? pendingSeekSec : static_cast<float>(pos);
            float maxDur = std::max(1.0f, static_cast<float>(dur));
            bool dragging = false;
            bool changed = ctx.SliderFloat(seekPos, 0.0f, maxDur, -1, 22, "", &dragging);
            if (dragging) {
                wasDraggingSeek = true;
                pendingSeekSec = seekPos;
            } else if (wasDraggingSeek || changed) {
                float target = wasDraggingSeek ? pendingSeekSec : seekPos;
                wasDraggingSeek = false;
                engine.SeekTo(static_cast<double>(target));
                if (onSyncNotification) onSyncNotification();
            }

            std::string shufLbl = std::string(KTUI_Icons::Shuffle);
            Color shufBg = shuffleEnabled ? ctx.style.toggleActive : ctx.style.secondaryBtn;
            if (ctx.Button(shufLbl, 44, 38, shufBg, ctx.style.secondaryBtnHover)) {
                shuffleEnabled = !shuffleEnabled;
                ctx.Toast(shuffleEnabled ? "Aleatório ativado" : "Aleatório desativado", ctx.style.accent, 1500);
            }

            ctx.SameLine();
            std::vector<std::string> mainBtns = {
                std::string(KTUI_Icons::SkipBack),
                engine.isPlaying.load() ? std::string(KTUI_Icons::Pause) : std::string(KTUI_Icons::Play),
                std::string(KTUI_Icons::SkipForward)
            };
            int availForMain = std::max(140, (ctx.GetAvailWidth() / static_cast<int>(std::max(1.0f, ctx.dpiScale))) - 52);
            int btnW = std::max(42, (availForMain - 16) / 3);
            int startX = ctx.GetCursorX();
            int startY = ctx.GetCursorY();
            for (int i = 0; i < 3; ++i) {
                ctx.SetCursorPos(startX + i * static_cast<int>((btnW + 8) * ctx.dpiScale), startY);
                Color bg = (i == 1) ? Color(0, 0, 0, 0) : ctx.style.secondaryBtn;
                if (ctx.Button(mainBtns.at(static_cast<size_t>(i)), btnW, 38, bg)) {
                    if (i == 0) PlayPrevious();
                    else if (i == 1) engine.TogglePlayPause();
                    else PlayNext(false);
                }
            }

            ctx.SameLineRight(44);
            std::string repLbl = (repeatMode == RepeatMode::Single) ? std::string(KTUI_Icons::Repeat1) : std::string(KTUI_Icons::Repeat);
            Color repBg = (repeatMode != RepeatMode::Off) ? ctx.style.toggleActive : ctx.style.secondaryBtn;
            if (ctx.Button(repLbl, 44, 38, repBg, ctx.style.secondaryBtnHover)) {
                repeatMode = static_cast<RepeatMode>((static_cast<int>(repeatMode) + 1) % 3);
                const char* msg = (repeatMode == RepeatMode::Off) ? "Repetir: Off"
                                : (repeatMode == RepeatMode::Folder) ? "Repetir: Pasta" : "Repetir: 1 Faixa";
                ctx.Toast(msg, ctx.style.accent, 1500);
            }
        }
    }

    void RenderModals(KTUI::Context& ctx) {
        if (auto m = ctx.Modal("modal_perm", 340, 215)) {
            if (!needsStoragePermission) {
                ctx.CloseCurrentPopup();
            } else {
                std::string hdr = std::string(KTUI_Icons::ShieldAlert) + "  PERMISSÃO NECESSÁRIA";
                ctx.TextColored(ctx.style.warning, hdr, true);
                ctx.Separator();
                ctx.TextWrapped("Conceda acesso aos arquivos para navegar pelas pastas de áudio e vídeo.");
                ctx.Spacing(6);
                std::vector<std::string> btns = { "Conceder Acesso", "Agora Não" };
                int hit = ctx.ButtonRow(btns, 38);
                if (hit == 0 && onRequestStoragePermission) onRequestStoragePermission();
                else if (hit == 1) { needsStoragePermission = false; ctx.CloseCurrentPopup(); }
            }
        }
        if (auto m = ctx.Modal("modal_licenses", 345, 345)) {
            std::string hdr = std::string(KTUI_Icons::Info) + "  LICENÇAS & SOBRE";
            ctx.TextColored(ctx.style.accent, hdr, true);
            ctx.Separator();
            if (auto c = ctx.Child("lic_list", -1, 215, true)) {
                ctx.Text("Worick B. Audio Player", true);
                ctx.TextSmall("Player nativo C++17 por pastas com suporte a áudio e vídeos.", ctx.style.textDim);
                ctx.Spacing(4);
                ctx.KeyValue("FFmpeg 8.1", "GNU GPLv2+ (Decodificação & atempo)", ctx.style.accent);
                ctx.KeyValue("AAudio NDK", "Android Native Audio API", ctx.style.text);
                ctx.KeyValue("KiraThorneUI", "Worick B.", ctx.style.accent);
                ctx.KeyValue("NanoVG", "Zlib License", ctx.style.accent);
                ctx.KeyValue("Lucide Icons", "ISC / MIT License", ctx.style.text);
            }
            ctx.Spacing(4);
            if (ctx.Button("Fechar", -1, 38)) ctx.CloseCurrentPopup();
        }
    }

    void RenderSideMenu(KTUI::Context& ctx) {
        if (auto drawer = ctx.SideMenu("player_drawer", sideMenuOpen, 290)) {
            std::string hdr = std::string(KTUI_Icons::Settings) + "  Menu & Ajustes";
            ctx.TextTitle(hdr, ctx.style.accent);
            ctx.SameLineRight(36);
            if (ctx.Button(std::string(KTUI_Icons::SquareX), 36, 30, ctx.style.secondaryBtn, ctx.style.secondaryBtnHover)) {
                if (CanToggleSideMenu()) {
                    sideMenuOpen = false;
                }
            }
            ctx.Separator();

            ctx.SeparatorText("REPRODUÇÃO");
            std::vector<std::string> speeds = { "0.75x", "1.0x", "1.25x", "1.5x", "2.0x" };
            static const std::array<float, 5> kSpeedVals = { 0.75f, 1.0f, 1.25f, 1.5f, 2.0f };
            if (ctx.SegmentedControl(speedIdx, speeds, -1, 34)) {
                engine.SetSpeed(kSpeedVals.at(static_cast<size_t>(speedIdx)));
                if (onSyncNotification) onSyncNotification();
            }

            std::vector<std::string> timers = { "Timer Off", "15m", "30m", "60m" };
            static const std::array<int, 4> kTimerMins = { 0, 15, 30, 60 };
            if (ctx.SegmentedControl(sleepMinutesIdx, timers, -1, 34)) {
                int mins = kTimerMins.at(static_cast<size_t>(sleepMinutesIdx));
                if (mins > 0) {
                    using namespace std::chrono;
                    uint64_t now = static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
                    sleepDeadlineMs = now + static_cast<uint64_t>(mins) * 60000ULL;
                    ctx.Toast("Sleep Timer: " + std::to_string(mins) + " min", ctx.style.accent, 2000);
                } else {
                    sleepDeadlineMs = 0;
                    ctx.Toast("Sleep Timer desativado", ctx.style.textDim, 1500);
                }
            }

            if (ctx.ToggleSwitch("Ignorar Foco de Áudio", ignoreAudioFocus)) {
                if (onIgnoreFocusChanged) onIgnoreFocusChanged(ignoreAudioFocus);
                if (onSaveConfig) onSaveConfig();
            }

            if (!bookmarks.empty()) {
                ctx.SeparatorText("PASTAS FAVORITAS");
                for (size_t i = 0; i < bookmarks.size(); ++i) {
                    auto bScope = ctx.ID(static_cast<int>(500 + i));
                    fs::path bp(bookmarks.at(i));
                    std::string bLbl = std::string(KTUI_Icons::Star) + " " + bp.filename().string();
                    if (ctx.SelectableRow(bLbl, "", currentDir == bp, 36)) {
                        currentDir = bp;
                        RefreshDirectory();
                        if (onSaveConfig) onSaveConfig();
                        sideMenuOpen = false;
                    }
                }
            }

            ctx.SeparatorText("APARÊNCIA & SISTEMA");
            ctx.AlignText().Text("Tema", false);
            ctx.SameLineRight(125);
            if (ctx.ThemeSwitcherButton(125, 32) && onSaveConfig) onSaveConfig();

            if (ctx.ToggleSwitch("Animação de Fundo", ctx.style.enableBackdropAnim)) {
                if (onSaveConfig) onSaveConfig();
                ctx.RequestRedraw(true);
            }

            std::string updLbl = std::string(KTUI_Icons::RefreshCw) + (checkingUpdate ? " Verificando" : " Verificar Atualização");
            if (ctx.SelectableRow(updLbl, updateStatusText, updateAvailable, 38) && !checkingUpdate) {
                checkingUpdate = true;
                updateStatusText = "Buscando";
                if (onCheckUpdate) onCheckUpdate(appVersion);
            }
            if (updateAvailable) {
                std::string dlLbl = std::string(KTUI_Icons::ExternalLink) + " Baixar nova versão";
                if (ctx.SelectableRow(dlLbl, "", true, 36) && onOpenUrl) {
                    onOpenUrl(latestReleaseUrl);
                }
            }

            std::string ghLbl = std::string(KTUI_Icons::ExternalLink) + " Repositório GitHub";
            if (ctx.SelectableRow(ghLbl, "worick-b", false, 38) && onOpenUrl) {
                onOpenUrl(std::string("https://github.com") + "/worick-b/Audio-Player");
            }

            std::string licLbl = std::string(KTUI_Icons::Info) + " Licenças & Créditos FOSS";
            if (ctx.SelectableRow(licLbl, "", false, 38)) {
                sideMenuOpen = false;
                ctx.OpenPopup("modal_licenses");
            }
        }
    }

    void Render(KTUI::Context& ctx) {
        if (engine.trackFinished.exchange(false)) PlayNext(true);
        if (sleepDeadlineMs > 0) {
            using namespace std::chrono;
            uint64_t now = static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
            if (now >= sleepDeadlineMs) {
                sleepDeadlineMs = 0;
                sleepMinutesIdx = 0;
                engine.SetPaused(true);
            }
        }
        RenderHeader(ctx);
        RenderFolderList(ctx);
        RenderNowPlayingBar(ctx);
        if (needsStoragePermission) ctx.OpenPopup("modal_perm");
        RenderModals(ctx);
        RenderSideMenu(ctx);
        menuOpenedThisFrame = false;
        dirChangedThisFrame = false;
    }
};

} // namespace WorickBPlayer
