// =============================================================================
// NakedStart — SKSE plugin (plugin-less, sem ESP)
//
// Objetivo: começar QUALQUER jogo novo PELADO de verdade — desequipa e REMOVE
// do inventário toda armadura/roupa/jóia, sem deixar nada pra vestir. Funciona
// com qualquer alternate-start (ASLAL, Skyrim Unbound, Realm of Lorkhan, Quick
// Start…) ou vanilla, porque NÃO toca em nenhum record (nem MQ101, nem o
// Player) — só age no player em runtime. Zero conflito por construção.
//
// ---------------------------------------------------------------------------
// v1.1.0 — motor novo (a janela fixa de 4s da v1.0.x era o bug)
//
// A v1.0.x parava de tirar roupa 4 segundos depois que o jogo "começava de
// verdade". Isso perde qualquer start mod que entrega a roupa DEPOIS desses 4s
// — o Quick Start é exatamente esse caso: MessageBox de escolha → fade →
// RemoveAllItems → Wait(1) → AddItem(prisoner gear) → Wait(1) → EquipItem →
// ShowRaceMenu. Quando o gear entra, a janela da v1.0.x já tinha queimado.
//
// Agora a janela não é um cronômetro: ela fecha por EVENTO.
//   - Fica ARMADA (tirando roupa a cada tick) desde o kNewGame.
//   - ADORMECE ("dormant") só depois de N segundos seguidos em que o jogador
//     TEM controle, o jogo NÃO está pausado e NADA foi removido — ou seja,
//     depois que a intro claramente acabou. Menu/loading/cutscene com controle
//     desabilitado não contam, então cinemática longa (carroça da Helgen) e
//     MessageBox de start mod não gastam a janela.
//   - REARMA em teleporte/troca de cell: é a assinatura de todo start mod
//     ("agora você começa AQUI") e é exatamente quando o gear é entregue.
//   - FECHA DE VEZ (permanente) quando o jogador abre um menu de item
//     (Inventário/Contêiner/Loja/Presente). Ninguém veste nada sem passar por
//     um desses — então esse é o sinal exato de "a roupa daqui pra frente é
//     escolha do jogador, não do start mod". Depois disso o mod nunca mais
//     mexe em nada.
//   - Teto absoluto (default 20 min) como trava de segurança.
//
// Tudo configurável em Data/SKSE/Plugins/NakedStart.ini (opcional).
// =============================================================================
// RE/Skyrim.h PRIMEIRO: na CommonLibSSE-NG 16.x o SKSE/SKSE.h puxa <windows.h> (via spdlog) e o
// macro MAX_PATH quebra o REX::W32::MAX_PATH dos headers RE se eles vierem depois.
#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <spdlog/sinks/basic_file_sink.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <string>
#include <thread>

namespace {
    using namespace std::chrono_literals;

    // ---------------------------------------------------------------- config
    struct Config {
        float settleSeconds    = 45.0f;   // silêncio (com controle) pra adormecer
        float maxMinutes       = 20.0f;   // teto absoluto da sessão de start
        bool  stopOnItemMenu   = true;    // menu de item = fim definitivo
        bool  dormantOnLootMenu = true;   // QuickLoot/LootMenu = adormece (rearmável)
        bool  rearmOnTeleport  = true;    // teleporte/cell nova rearma
        float teleportDistance = 1500.0f; // salto de posição que conta como teleporte
        bool  keepJewelry      = false;   // manter anel/amuleto/circlet
        bool  unequipQuestArmor = true;   // item de quest: desequipa, não remove
    };

    Config g_cfg;

    std::string Trim(std::string s) {
        const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
        s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
        return s;
    }

    bool ParseBool(const std::string& v) {
        return v == "1" || v == "true" || v == "True" || v == "TRUE";
    }

    void LoadConfig() {
        // cwd do jogo = raiz do Skyrim; INI é opcional.
        std::ifstream in("Data/SKSE/Plugins/NakedStart.ini");
        if (!in) {
            SKSE::log::info("NakedStart: sem INI — usando defaults");
            return;
        }
        std::string line;
        while (std::getline(in, line)) {
            if (auto cut = line.find_first_of(";#"); cut != std::string::npos)
                line.erase(cut);
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const auto key = Trim(line.substr(0, eq));
            const auto val = Trim(line.substr(eq + 1));
            if (val.empty()) continue;
            try {
                if (key == "fSettleSeconds")         g_cfg.settleSeconds    = std::stof(val);
                else if (key == "fMaxMinutes")       g_cfg.maxMinutes       = std::stof(val);
                else if (key == "fTeleportDistance") g_cfg.teleportDistance = std::stof(val);
                else if (key == "bStopOnItemMenu")   g_cfg.stopOnItemMenu   = ParseBool(val);
                else if (key == "bDormantOnLootMenu") g_cfg.dormantOnLootMenu = ParseBool(val);
                else if (key == "bRearmOnTeleport")  g_cfg.rearmOnTeleport  = ParseBool(val);
                else if (key == "bKeepJewelry")      g_cfg.keepJewelry      = ParseBool(val);
                else if (key == "bUnequipQuestArmor") g_cfg.unequipQuestArmor = ParseBool(val);
            } catch (...) {
                SKSE::log::warn("NakedStart: valor inválido no INI para '{}'", key);
            }
        }
        SKSE::log::info(
            "NakedStart: INI lido — settle={}s max={}min stopOnItemMenu={} rearmOnTeleport={} keepJewelry={}",
            g_cfg.settleSeconds, g_cfg.maxMinutes, g_cfg.stopOnItemMenu,
            g_cfg.rearmOnTeleport, g_cfg.keepJewelry);
    }

    // ----------------------------------------------------------------- estado
    constexpr auto kTick = 250ms;

    // Geração do "novo jogo" corrente: se o jogador começa outro jogo novo na
    // mesma sessão, a geração muda e o agendador antigo se aposenta sozinho.
    std::atomic<int>  g_gen{0};
    std::atomic<bool> g_finished{false};  // fim definitivo (menu de item / teto)
    std::atomic<bool> g_running{false};   // há sessão de start ativa?

    // Só main thread mexe nestes:
    int                g_settleTicks   = 0;
    bool               g_dormant       = false;
    bool               g_haveAnchor    = false;
    RE::TESObjectCELL* g_lastCell      = nullptr;
    RE::NiPoint3       g_lastPos{};
    int                g_totalRemoved  = 0;
    // 1.2.1: o LootMenu só faz adormecer DEPOIS da primeira passada com o jogador no controle.
    // Na 1.2.0 o QuickLoot abria a janelinha do barril ao lado do jogador AINDA NO RACEMENU
    // (jogo pausado = nenhuma passada de strip) e o mod adormecia sem tirar nada (30/11/2026).
    bool               g_controlSeen   = false;

    // ------------------------------------------------------------------ strip
    bool IsJewelry(RE::TESObjectARMO* a_armo) {
        using Slot = RE::BGSBipedObjectForm::BipedObjectSlot;
        constexpr auto kJewelry =
            static_cast<std::uint32_t>(Slot::kAmulet) |
            static_cast<std::uint32_t>(Slot::kRing) |
            static_cast<std::uint32_t>(Slot::kCirclet);
        // NG 16.x: GetSlotMask() devolve REX::EnumSet, nao o enum cru; .underlying() da o uint32.
        const std::uint32_t mask = a_armo->GetSlotMask().underlying();
        return mask != 0 && (mask & ~kJewelry) == 0;
    }

    // Remove toda armadura/roupa/jóia do inventário do player (RemoveItem
    // desequipa automaticamente). Roda na MAIN THREAD. Devolve quantas peças.
    int StripPlayerOnce(RE::PlayerCharacter* a_player) {
        auto inv = a_player->GetInventory([](RE::TESBoundObject& obj) {
            return obj.IsArmor();  // TESObjectARMO = armaduras, roupas e jóias
        });

        int removed = 0;
        for (auto& [obj, data] : inv) {
            const auto  count = data.first;
            const auto& entry = data.second;
            if (!obj || count <= 0) continue;

            if (g_cfg.keepJewelry) {
                if (auto* armo = obj->As<RE::TESObjectARMO>(); armo && IsJewelry(armo))
                    continue;
            }

            // Item de quest: NUNCA remover (quebra quest). Só desequipa, pra
            // ficar pelado mesmo assim (ex.: algemas de prisioneiro).
            if (entry && entry->IsQuestObject()) {
                if (g_cfg.unequipQuestArmor && entry->IsWorn()) {
                    if (auto* eq = RE::ActorEquipManager::GetSingleton()) {
                        eq->UnequipObject(a_player, obj, nullptr, 1, nullptr,
                                          false, false, false);
                        SKSE::log::info("NakedStart: desequipado (item de quest) '{}'",
                                        obj->GetName());
                    }
                }
                continue;
            }

            a_player->RemoveItem(obj, count, RE::ITEM_REMOVE_REASON::kRemove,
                                 nullptr, nullptr);
            ++removed;
        }
        return removed;
    }

    void Finish(const char* a_why) {
        if (g_finished.exchange(true)) return;
        g_running.store(false);
        SKSE::log::info("NakedStart: encerrado ({}) — {} peças removidas no total",
                        a_why, g_totalRemoved);
    }

    // ------------------------------------------------------- tick main thread
    void MainTick(int gen) {
        if (gen != g_gen.load() || g_finished.load()) return;

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* ui     = RE::UI::GetSingleton();
        if (!player || !ui) return;

        // Loading / menu de char-gen / MessageBox de start mod: não conta tempo
        // nenhum. É isso que faz a janela sobreviver a intro longa.
        if (!player->Is3DLoaded() || ui->GameIsPaused()) {
            g_settleTicks = 0;
            return;
        }

        // Teleporte / troca de cell = "o start mod acabou de te colocar no
        // lugar de verdade". É aqui que quase todo start mod entrega o gear.
        const auto  pos  = player->GetPosition();
        auto* const cell = player->GetParentCell();
        bool teleported = false;
        if (!g_haveAnchor) {
            g_haveAnchor = true;
        } else if (cell != g_lastCell || pos.GetDistance(g_lastPos) > g_cfg.teleportDistance) {
            teleported = true;
        }
        g_lastCell = cell;
        g_lastPos  = pos;

        if (teleported && g_cfg.rearmOnTeleport) {
            if (g_dormant)
                SKSE::log::info("NakedStart: rearmado (teleporte/cell nova)");
            g_dormant     = false;
            g_settleTicks = 0;
        }

        if (g_dormant) return;

        const int removed = StripPlayerOnce(player);
        if (auto* cm = RE::ControlMap::GetSingleton(); cm && cm->IsMovementControlsEnabled())
            g_controlSeen = true;
        if (removed > 0) {
            g_totalRemoved += removed;
            g_settleTicks = 0;
            SKSE::log::info("NakedStart: removidas {} peças (total {})",
                            removed, g_totalRemoved);
            return;
        }

        // Só conta "silêncio" quando o jogador REALMENTE tem controle — assim
        // carroça da Helgen, fade e cutscene de start mod não gastam a janela.
        auto* controls = RE::ControlMap::GetSingleton();
        if (!controls || !controls->IsMovementControlsEnabled()) {
            g_settleTicks = 0;
            return;
        }

        const int settleTicksNeeded =
            std::max(1, static_cast<int>(g_cfg.settleSeconds * 1000.0f / 250.0f));
        if (++g_settleTicks >= settleTicksNeeded) {
            g_dormant     = true;
            g_settleTicks = 0;
            SKSE::log::info(
                "NakedStart: adormecido após {}s com o jogador no controle "
                "(rearma se houver teleporte)", g_cfg.settleSeconds);
        }
    }

    // Thread de TIMING. Não toca em RE:: — só dorme e despacha tasks pra main
    // thread (mesma disciplina do BetterParallelSkyrim: nada de RE:: em worker).
    void StripScheduler(int gen) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto cap = std::chrono::duration<float, std::ratio<60>>(g_cfg.maxMinutes);
        while (gen == g_gen.load() && !g_finished.load()) {
            if (std::chrono::steady_clock::now() - t0 > cap) {
                if (auto* task = SKSE::GetTaskInterface())
                    task->AddTask([] { Finish("teto de tempo"); });
                break;
            }
            std::this_thread::sleep_for(kTick);
            if (auto* task = SKSE::GetTaskInterface())
                task->AddTask([gen] { MainTick(gen); });
        }
    }

    // ------------------------------------------------- fim definitivo por menu
    class ItemMenuWatch : public RE::BSTEventSink<RE::MenuOpenCloseEvent> {
    public:
        static ItemMenuWatch* GetSingleton() {
            static ItemMenuWatch inst;
            return &inst;
        }

        RE::BSEventNotifyControl ProcessEvent(
            const RE::MenuOpenCloseEvent*                a_event,
            RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
        {
            if (!a_event || !a_event->opening) return RE::BSEventNotifyControl::kContinue;
            if (!g_running.load()) return RE::BSEventNotifyControl::kContinue;

            const auto& name = a_event->menuName;
            if (g_cfg.stopOnItemMenu &&
                (name == RE::InventoryMenu::MENU_NAME ||
                 name == RE::ContainerMenu::MENU_NAME ||
                 name == RE::BarterMenu::MENU_NAME ||
                 name == RE::GiftMenu::MENU_NAME)) {
                Finish("jogador abriu menu de item");
            } else if (g_cfg.dormantOnLootMenu && name == "LootMenu") {
                // QuickLoot & cia. pegam item SEM abrir ContainerMenu. Aqui a
                // gente só ADORMECE (não é fim definitivo): se depois disso um
                // start mod teleportar o jogador, o mod rearma e tira a roupa
                // que o start mod entregar.
                if (!g_controlSeen) {
                    SKSE::log::info("NakedStart: menu de loot ignorado (ainda na intro/RaceMenu, nenhuma passada no controle)");
                } else if (!g_dormant) {
                    g_dormant     = true;
                    g_settleTicks = 0;
                    SKSE::log::info("NakedStart: adormecido (menu de loot aberto)");
                }
            }
            return RE::BSEventNotifyControl::kContinue;
        }

    private:
        ItemMenuWatch() = default;
    };

    void OnSKSEMessage(SKSE::MessagingInterface::Message* msg) {
        if (!msg) return;

        switch (msg->type) {
        case SKSE::MessagingInterface::kDataLoaded:
            LoadConfig();
            if (auto* ui = RE::UI::GetSingleton()) {
                ui->AddEventSink<RE::MenuOpenCloseEvent>(ItemMenuWatch::GetSingleton());
                SKSE::log::info("NakedStart: watcher de menu de item registrado");
            }
            break;

        case SKSE::MessagingInterface::kNewGame: {
            const int gen = ++g_gen;  // aposenta agendador anterior, se houver
            g_finished.store(false);
            g_running.store(true);
            g_settleTicks  = 0;
            g_dormant      = false;
            g_haveAnchor   = false;
            g_lastCell     = nullptr;
            g_totalRemoved = 0;
            g_controlSeen  = false;
            std::thread(StripScheduler, gen).detach();
            SKSE::log::info("NakedStart: novo jogo detectado — janela ARMADA (gen {})", gen);
            break;
        }

        // Carregar um save encerra qualquer sessão de start pendente: o mod só
        // age em jogo novo, nunca num personagem já vestido.
        case SKSE::MessagingInterface::kPostLoadGame:
            if (g_running.load()) Finish("save carregado");
            break;

        default:
            break;
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* skse) {
    SKSE::Init(skse);

    if (auto path = SKSE::log::log_directory()) {
        auto logger = spdlog::basic_logger_mt(
            "NakedStart", (*path / "NakedStart.log").string(), true);
        spdlog::set_default_logger(std::move(logger));
        spdlog::set_level(spdlog::level::info);
        spdlog::flush_on(spdlog::level::info);
    }

    SKSE::log::info("NakedStart v1.2.1 carregado");

    auto* msg = SKSE::GetMessagingInterface();
    if (!msg || !msg->RegisterListener(OnSKSEMessage)) {
        SKSE::log::error("NakedStart: falha ao registrar listener SKSE");
        return false;
    }
    return true;
}

// SKSEPluginInfo gera os DOIS exports que o SKSE procura por nome: SKSEPlugin_Version
// (SKSE do AE 1.6.x) e SKSEPlugin_Query (SKSE do SE 1.5.97). O export feito a mao ate a
// 1.1.0 so tinha o Version e a DLL nem carregava no 1.5.97 (21/10/2026).
// 14/11/2026 (1.2.0, Skyrim 1.7.104): na CommonLibSSE-NG 16.x o RuntimeCompatibility so liga o
// bit do Address Library com VersionIndependence::AddressLibrary; o AddressLibraryPost1_6_629
// de antes deixaria o versionIndependence ZERADO e o SKSE recusaria a DLL. O
// StructCompatibility padrao (Independent) grava AddressLibraryV5 | NoStructUse, que e o que
// o SKSE 2.3.x do 1.7.99+ exige.
SKSEPluginInfo(
    .Version = { 1, 2, 1, 0 },
    .Name = "NakedStart",
    .Author = "Deeme",
    .RuntimeCompatibility = SKSE::VersionIndependence::AddressLibrary);
