#include "HumanView.h"
#include "../GameApp/BaseGameApp.h"
#include "../GameApp/BaseGameLogic.h"
#include "../GameApp/GameSaves.h"
#include "../GameApp/HapticFeedback.h"
#include "../GameApp/SaveBridge.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#include "../Events/EventMgr.h"
#include "../Events/Events.h"
#include "../Audio/Audio.h"
#include "../Resource/Loaders/MidiLoader.h"
#include "../Resource/Loaders/WavLoader.h"
#include "../Resource/Loaders/XmlLoader.h"
#include "../Resource/Loaders/PcxLoader.h"
#include "../Graphics2D/Image.h"
#include "../Util/PrimeSearch.h"
#include "ScoreScreen/EndLevelScoreScreen.h"

const uint32 g_InvalidGameViewId = 0xFFFFFFFF;

HumanView::HumanView(RenderBackend* renderer)
    :
    m_bRendering(true),
    m_bPostponeRenderPresent(false),
    m_CursorFrameIdx(0),
    m_CursorAccumMs(0)
{
    SDL_ShowCursor(SDL_DISABLE);
    m_pProcessMgr = new ProcessMgr();

    m_ViewId = INVALID_GAME_VIEW_ID;

    RegisterAllDelegates();

    if (renderer)
    {
        m_pScene.reset(new ScreenElementScene(renderer));
        m_pCamera.reset(new CameraNode(Point(0, 0), 0, 0));
        m_pHUD.reset(new ScreenElementHUD());

        m_pScene->AddChild(INVALID_ACTOR_ID, m_pCamera);
        m_pScene->SetCamera(m_pCamera);

        //m_pConsole = unique_ptr<Console>(new Console(g_pApp->GetWindowSize().x, g_pApp->GetWindowSize().y / 2,
            //g_pApp->GetConsoleFont(), renderer, "console02.tga"));

        m_pConsole = unique_ptr<Console>(new Console(g_pApp->GetConsoleConfig(), renderer, g_pApp->GetWindow()));
    }
}

HumanView::~HumanView()
{
    RemoveAllDelegates();

    while (!m_ScreenElements.empty())
    {
        m_ScreenElements.pop_front();
    }

    SAFE_DELETE(m_pProcessMgr);
}

void HumanView::RegisterConsoleCommandHandler(void(*handler)(const char*, void*), void* userdata)
{
    if (m_pConsole)
    {
        m_pConsole->SetCommandHandler(handler, (void*)m_pConsole.get());
    }
}

void HumanView::VOnRender(uint32 msDiff)
{
    //PROFILE_CPU("HumanView Render");

    m_CurrentTick = SDL_GetTicks();
    if (m_CurrentTick == m_LastDraw)
    {
        return;
    }

    if (!m_bRendering)
    {
        return;
    }

    RenderBackend* renderer = g_pApp->GetRenderer();

    if (m_RunFullSpeed || true)
    {
        //PROFILE_CPU(".");

        // If we render out of bounds, render it as black color
        renderer->Clear(RBColor{ 0, 0, 0, 255 });

        // Sort screen elements
        m_ScreenElements.sort(SortBy_SharedPtr_Content<IScreenElement>());

        for (shared_ptr<IScreenElement>& screenElement : m_ScreenElements)
        {
            if (screenElement->VIsVisible())
            {
                screenElement->VOnRender(msDiff);
            }
        }
        //LOG("SCREEN ELEMENTS: " + ToStr(m_ScreenElements.size()))

        g_pApp->GetGameLogic()->VRenderDiagnostics(renderer, m_pCamera);

        m_pConsole->OnRender(renderer);

        // Lazy-load cursor frames on first render (resource cache is guaranteed ready by then)
        if (m_CursorFrames.empty())
        {
            for (int i = 1; i <= 19; i++)
            {
                char path[64];
                snprintf(path, sizeof(path), "/states/menu/images/cursor/cursor%02d.pcx", i);
                // PCX palette index 0 = magenta-pink (R=255, G=0, B=132) — use as color key
                shared_ptr<Image> pFrame = PcxResourceLoader::LoadAndReturnImage(path, true, { 255, 0, 132, 0 });
                if (pFrame)
                    m_CursorFrames.push_back(pFrame);
            }
        }

        // Draw the custom cursor only when a menu is active (main/loading menu
        // or the in-game quick menu) — IsMenuActive() is the shared source of
        // truth for that condition.
        bool showCursor = g_pApp->IsMenuActive();
#ifdef __EMSCRIPTEN__
        // The mouse cursor only makes sense when the mouse is the active input.
        // Touch has no hovering pointer (cursor would stick at the last tap) and
        // gamepad navigates without one — so show the cursor only for mouse.
        // Self-corrects: moving the mouse brings it back on hybrid setups.
        if (!g_pApp->WasLastInputMouse()) showCursor = false;
#endif
        if (showCursor && !m_CursorFrames.empty())
        {
            int mouseX, mouseY;
#ifdef __EMSCRIPTEN__
            mouseX = g_pApp->GetPointerX();
            mouseY = g_pApp->GetPointerY();
#else
            SDL_GetMouseState(&mouseX, &mouseY);
#endif

            shared_ptr<Image> pCursor = m_CursorFrames[m_CursorFrameIdx];
            SDL_Rect destRect = { mouseX, mouseY, pCursor->GetWidth(), pCursor->GetHeight() };
            renderer->Copy(pCursor->GetTexture(), NULL, RBRectFrom(destRect), RBFlip::None);
        }

        if (!m_bPostponeRenderPresent)
        {
            renderer->Present();
        }
    }
}

void HumanView::VOnUpdate(uint32 msDiff)
{
    m_pProcessMgr->UpdateProcesses(msDiff);

    m_pConsole->OnUpdate(msDiff);

    for (shared_ptr<IScreenElement> &element : m_ScreenElements)
    {
        element->VOnUpdate(msDiff);
    }

    if (!m_CursorFrames.empty())
    {
        const uint32 CURSOR_FRAME_MS = 100;
        m_CursorAccumMs += msDiff;
        if (m_CursorAccumMs >= CURSOR_FRAME_MS)
        {
            m_CursorFrameIdx = (m_CursorFrameIdx + m_CursorAccumMs / CURSOR_FRAME_MS) % (int)m_CursorFrames.size();
            m_CursorAccumMs %= CURSOR_FRAME_MS;
        }
    }
}

bool HumanView::VOnEvent(SDL_Event& evt)
{
    // First let console try to eat this event
    if (m_pConsole->OnEvent(evt))
    {
        //LOG("command eaten !");
        return true;
    }

    // Then screen layers in reverse order
    for (ScreenElementList::reverse_iterator i = m_ScreenElements.rbegin(); i != m_ScreenElements.rend(); ++i)
    {
        if ((*i)->VIsVisible())
        {
            if ((*i)->VOnEvent(evt))
            {
                return true;
            }
        }
    }

    

    switch (evt.type)
    {
        case SDL_KEYDOWN:
        {
            if (evt.key.repeat == 0)
            {
                bool ingameMenuVisible = m_pIngameMenu && m_pIngameMenu->VIsVisible();

                if (SDL_GetScancodeFromKey(evt.key.keysym.sym) == SDL_SCANCODE_ESCAPE &&
                    g_pApp->GetGameLogic()->GetGameState() == GameState_IngameRunning &&
                    m_pIngameMenu &&
                    !ingameMenuVisible)
                {
                    m_pIngameMenu->VSetVisible(true);
                    return true;
                }

                // Don't feed new gameplay input to the player while the ingame menu
                // is open, otherwise the character keeps responding in the background.
                if (!ingameMenuVisible)
                {
                    return m_pKeyboardHandler->VOnKeyDown(evt.key.keysym.sym);
                }
                return false;
            }
            break;
        }
        case SDL_KEYUP:
        {
            if (evt.key.repeat == 0)
            {
                // Always forward key-up so a key held when the menu opened gets
                // cleared on release — prevents the player bolting when the menu closes.
                return m_pKeyboardHandler->VOnKeyUp(evt.key.keysym.sym);
            }
            break;
        }

        case SDL_UserTouchEvent:
        {
            if (m_pTouchHandler) {
                const Touch_Event &touchEvent = *((Touch_Event *)evt.user.data1);
                return m_pTouchHandler->VOnTouch(touchEvent);
            }
            break;
        }

        case SDL_MOUSEMOTION:
        {
            return m_pPointerHandler->VOnPointerMove(evt.motion);
        }
        case SDL_MOUSEBUTTONDOWN:
        {
            return m_pPointerHandler->VOnPointerButtonDown(evt.button);
        }
        case SDL_MOUSEBUTTONUP:
        {
            return m_pPointerHandler->VOnPointerButtonUp(evt.button);
        }
        default:
            return false;
    }

    return false;
}

bool HumanView::VOnGamepadEvent(const AppEvent& evt)
{
    switch (evt.type) {
        case AppEventType::GamepadButtonDown:
        {
            GameState gameState = g_pApp->GetGameLogic()->GetGameState();
            // Any active menu — quick menu, main menu, OR the game-over screen.
            bool menuActive = g_pApp->IsMenuActive();


            // Handle Start button for pause menu (like ESC key)
            if (evt.gamepadButton.button == GamepadButton::Start &&
                gameState == GameState_IngameRunning &&
                m_pIngameMenu &&
                !m_pIngameMenu->VIsVisible())
            {
                m_pIngameMenu->VSetVisible(true);
                return true;
            }

            // Handle gamepad input for menus (main menu, quick menu, or game-over)
            bool inMenu = (gameState == GameState_Menu || menuActive);

            if (inMenu)
            {
                // Convert gamepad buttons to SDL keyboard events for menu navigation
                SDL_Event sdlEvt = {0};
                sdlEvt.type = SDL_KEYDOWN;
                sdlEvt.key.repeat = 0;

                bool handled = false;
                switch (evt.gamepadButton.button)
                {
                    case GamepadButton::A:
                        sdlEvt.key.keysym.sym = SDLK_RETURN;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_RETURN;
                        handled = true;
                        break;
                    case GamepadButton::B:
                        sdlEvt.key.keysym.sym = SDLK_ESCAPE;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_ESCAPE;
                        handled = true;
                        break;
                    case GamepadButton::DPadUp:
                        sdlEvt.key.keysym.sym = SDLK_UP;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_UP;
                        handled = true;
                        break;
                    case GamepadButton::DPadDown:
                        sdlEvt.key.keysym.sym = SDLK_DOWN;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_DOWN;
                        handled = true;
                        break;
                    case GamepadButton::DPadLeft:
                        sdlEvt.key.keysym.sym = SDLK_LEFT;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_LEFT;
                        handled = true;
                        break;
                    case GamepadButton::DPadRight:
                        sdlEvt.key.keysym.sym = SDLK_RIGHT;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_RIGHT;
                        handled = true;
                        break;
                    case GamepadButton::Start:
                        sdlEvt.key.keysym.sym = SDLK_RETURN;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_RETURN;
                        handled = true;
                        break;
                    // Block these buttons in menus (no menu function, prevent game actions)
                    case GamepadButton::X:
                    case GamepadButton::Y:
                    case GamepadButton::LeftBumper:
                    case GamepadButton::RightBumper:
                    case GamepadButton::LeftTrigger:
                    case GamepadButton::RightTrigger:
                        return true;  // Consume the event, do nothing
                    default:
                        break;
                }

                if (handled)
                {
                    // Send to visible menu
                    if (m_pIngameMenu && m_pIngameMenu->VIsVisible())
                    {
                        return m_pIngameMenu->VOnEvent(sdlEvt);
                    }
                    // For main menu, let it fall through to screen elements
                    for (auto& pScreenElement : m_ScreenElements)
                    {
                        if (pScreenElement->VIsVisible() && pScreenElement->VOnEvent(sdlEvt))
                        {
                            return true;
                        }
                    }
                    return true;
                }
            }

            // Forward to gamepad handler for in-game controls (only if no menu active)
            if (!menuActive && m_pGamepadHandler) {
                return m_pGamepadHandler->VOnGamepadButtonDown(
                    evt.gamepadButton.button, evt.gamepadButton.value);
            }
            return false;
        }

        case AppEventType::GamepadButtonUp:
        {
            // Always forward button-up (even while the menu is open) so a d-pad
            // direction released during the pause gets cleared — otherwise the
            // held-direction state sticks and the player moves on unpause. Mirrors
            // the keyboard key-up handling.
            if (m_pGamepadHandler) {
                return m_pGamepadHandler->VOnGamepadButtonUp(evt.gamepadButton.button);
            }
            return false;
        }

        case AppEventType::GamepadAxis:
        {
            // Handle analog stick for menu navigation
            GameState gameState = g_pApp->GetGameLogic()->GetGameState();
            bool menuActive = g_pApp->IsMenuActive();
            bool inMenu = (gameState == GameState_Menu || menuActive);

            if (inMenu && evt.gamepadAxis.axis == GamepadAxis::LeftStickY)
            {
                static float lastAxisValue = 0.0f;
                float value = evt.gamepadAxis.value;

                // Trigger menu navigation when crossing threshold
                const float threshold = 0.5f;
                bool wasOver = fabs(lastAxisValue) >= threshold;
                bool nowOver = fabs(value) >= threshold;

                if (nowOver && !wasOver)
                {
                    SDL_Event sdlEvt = {0};
                    sdlEvt.type = SDL_KEYDOWN;
                    sdlEvt.key.repeat = 0;

                    if (value < -threshold) {
                        sdlEvt.key.keysym.sym = SDLK_UP;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_UP;
                    } else {
                        sdlEvt.key.keysym.sym = SDLK_DOWN;
                        sdlEvt.key.keysym.scancode = SDL_SCANCODE_DOWN;
                    }

                    if (m_pIngameMenu && m_pIngameMenu->VIsVisible())
                    {
                        m_pIngameMenu->VOnEvent(sdlEvt);
                    }
                    else
                    {
                        for (auto& pScreenElement : m_ScreenElements)
                        {
                            if (pScreenElement->VIsVisible() && pScreenElement->VOnEvent(sdlEvt))
                            {
                                break;
                            }
                        }
                    }
                }
                lastAxisValue = value;
                return true;
            }

            // Forward to gamepad handler for in-game controls (only if no menu active)
            if (!menuActive && m_pGamepadHandler) {
                return m_pGamepadHandler->VOnGamepadAxis(
                    evt.gamepadAxis.axis, evt.gamepadAxis.value);
            }
            return false;
        }

        default:
            return false;
    }
}

void HumanView::VOnLostDevice()
{

}

bool HumanView::EnterMenu(TiXmlElement* pMenuData)
{
    if (m_pMenu == nullptr)
    {
        m_pMenu.reset(new ScreenElementMenu(g_pApp->GetRenderer()));
        if (!m_pMenu->Initialize(pMenuData))
        {
            LOG_ERROR("Could not initialize ScreenElementMenu");
            return false;
        }
    }
    else
    {
        // The menu object is created once and reused. Initialize (which starts the
        // background music) only runs on first creation, so restart the menu music
        // explicitly when returning to the menu from gameplay.
        m_pMenu->PlayBackgroundMusic();
    }

    m_ScreenElements.clear();
    VPushElement(m_pMenu);

    return true;
}

void HumanView::LoadScoreScreen(TiXmlElement* pScoreScreenRootElem)
{
    m_ScreenElements.clear();
    m_pScene.reset();
    m_pHUD.reset();

    m_pCamera->SetParent(nullptr);
    Point defaultCameraPos(0, 0);
    m_pCamera->VSetPosition(defaultCameraPos);
    m_pCamera->SetTarget(nullptr);

    g_pApp->GetAudio()->StopAllSounds();

    LOG("Initializing score screen ...");
    shared_ptr<ScreenElementScoreScreen> pScoreScreen(new ScreenElementScoreScreen(g_pApp->GetRenderer()));
    if (pScoreScreen->Initialize(pScoreScreenRootElem))
    {
        LOG("Score screen initialized OK");
        pScoreScreen->SetCamera(m_pCamera);
        VPushElement(pScoreScreen);
        assert(m_ScreenElements.size() == 1);
    }
    else
    {
        LOG_ERROR("Failed to inizialize Score Screen !");
    }
}

bool HumanView::IsScoreScreenVisible()
{
    if (m_ScreenElements.empty()) return false;
    
    // Check if the only screen element is a score screen
    // ScreenElementScoreScreen stores score data and is the sole element during score screen display
    shared_ptr<IScreenElement> pElement = m_ScreenElements.front();
    
    // ScreenElementScoreScreen is a subclass of IScreenElement and Scene
    // Cast attempt: if it's valid, it's the score screen
    shared_ptr<ScreenElementScoreScreen> pScoreScreen = std::dynamic_pointer_cast<ScreenElementScoreScreen>(pElement);
    return (pScoreScreen != nullptr);
}

bool HumanView::LoadGame(TiXmlElement* pLevelXmlElem, LevelData* pLevelData)
{
    m_pScene->SortSceneNodesByZCoord();

    // Stop any currently playing music (e.g., menu music)
    g_pApp->GetAudio()->StopMusic();

    // Start playing background music
    m_CurrentLevelMusic = "/LEVEL" + ToStr(pLevelData->GetLevelNumber()) +
        "/MUSIC/PLAY.XMI";

    SoundInfo soundInfo(m_CurrentLevelMusic);
    soundInfo.isMusic = true;
    soundInfo.loops = -1;
    soundInfo.soundVolume = g_pApp->GetGameConfig()->musicVolume;

    IEventMgr::Get()->VQueueEvent(IEventDataPtr(new EventData_Request_Play_Sound(soundInfo)));

    return VLoadGameDelegate(pLevelXmlElem, pLevelData);
}

void HumanView::VPushElement(shared_ptr<IScreenElement> element)
{
    m_ScreenElements.push_front(element);
}

void HumanView::VRemoveElement(shared_ptr<IScreenElement> element)
{
    m_ScreenElements.remove(element);
}

void HumanView::VSetCameraOffset(int32 offsetX, int32 offsetY)
{
    if (m_pCamera)
    {
        m_pCamera->SetCameraOffset(offsetX, offsetY);
    }
    else
    {
        LOG_WARNING("Trying to set offset to nonexistant camera");
    }
}

void HumanView::RegisterAllDelegates()
{
    IEventMgr* pEventMgr = IEventMgr::Get();
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::NewHUDElementDelegate), EventData_New_HUD_Element::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::ScoreUpdatedDelegate), EventData_Updated_Score::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::LivesUpdatedDelegate), EventData_Updated_Lives::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::HealthUpdatedDelegate), EventData_Updated_Health::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::AmmoUpdatedDelegate), EventData_Updated_Ammo::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::AmmoTypeUpdatedDelegate), EventData_Updated_Ammo_Type::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::PowerupUpdatedTimeDelegate), EventData_Updated_Powerup_Time::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::PowerupUpdatedStatusDelegate), EventData_Updated_Powerup_Status::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::RequestPlaySoundDelegate), EventData_Request_Play_Sound::sk_EventType);
    pEventMgr->VAddListener(MakeDelegate(this, &HumanView::RequestResetLevelDelegate), EventData_Request_Reset_Level::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::LoadGameDelegate), EventData_Menu_LoadGame::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::SetVolumeDelegate), EventData_Set_Volume::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::SoundEnabledChangedDelegate), EventData_Sound_Enabled_Changed::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::ClawDiedDelegate), EventData_Claw_Died::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::TeleportActorDelegate), EventData_Teleport_Actor::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::EnterMenuDelegate), EventData_Enter_Menu::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::FinishedLevelDelegate), EventData_Finished_Level::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::ActorEnteredBossAreaDelegate), EventData_Entered_Boss_Area::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::BossFightEndedDelegate), EventData_Boss_Fight_Ended::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::IngameMenuEndGameDelegate), EventData_IngameMenu_End_Game::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::ResetSaveProgressDelegate), EventData_Reset_Save_Progress::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::ExportSaveDataDelegate), EventData_Export_Save_Data::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::ImportSaveDataDelegate), EventData_Import_Save_Data::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::StartNewGameDelegate), EventData_Start_New_Game::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::ResetSaveProgressFromManageSavesDelegate), EventData_Reset_Save_Progress_From_Manage_Saves::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::ToggleFullscreenDelegate), EventData_Menu_ToggleFullscreen::sk_EventType);
    IEventMgr::Get()->VAddListener(MakeDelegate(
        this, &HumanView::ToggleAspectRatioDelegate), EventData_Menu_ToggleAspectRatio::sk_EventType);

}

void HumanView::RemoveAllDelegates()
{
    IEventMgr* pEventMgr = IEventMgr::Get();
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::NewHUDElementDelegate), EventData_New_HUD_Element::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::ScoreUpdatedDelegate), EventData_Updated_Score::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::LivesUpdatedDelegate), EventData_Updated_Lives::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::HealthUpdatedDelegate), EventData_Updated_Health::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::AmmoUpdatedDelegate), EventData_Updated_Ammo::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::AmmoTypeUpdatedDelegate), EventData_Updated_Ammo_Type::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::PowerupUpdatedTimeDelegate), EventData_Updated_Powerup_Time::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::PowerupUpdatedStatusDelegate), EventData_Updated_Powerup_Status::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::RequestPlaySoundDelegate), EventData_Request_Play_Sound::sk_EventType);
    pEventMgr->VRemoveListener(MakeDelegate(this, &HumanView::RequestResetLevelDelegate), EventData_Request_Reset_Level::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::LoadGameDelegate), EventData_Menu_LoadGame::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::SetVolumeDelegate), EventData_Set_Volume::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::SoundEnabledChangedDelegate), EventData_Sound_Enabled_Changed::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::ClawDiedDelegate), EventData_Claw_Died::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::TeleportActorDelegate), EventData_Teleport_Actor::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::EnterMenuDelegate), EventData_Enter_Menu::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::FinishedLevelDelegate), EventData_Finished_Level::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::ActorEnteredBossAreaDelegate), EventData_Entered_Boss_Area::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::BossFightEndedDelegate), EventData_Boss_Fight_Ended::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::BossFightEndedDelegate), EventData_Boss_Fight_Ended::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::ResetSaveProgressDelegate), EventData_Reset_Save_Progress::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::ExportSaveDataDelegate), EventData_Export_Save_Data::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::ImportSaveDataDelegate), EventData_Import_Save_Data::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::StartNewGameDelegate), EventData_Start_New_Game::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::ResetSaveProgressFromManageSavesDelegate), EventData_Reset_Save_Progress_From_Manage_Saves::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::ToggleFullscreenDelegate), EventData_Menu_ToggleFullscreen::sk_EventType);
    IEventMgr::Get()->VRemoveListener(MakeDelegate(
        this, &HumanView::ToggleAspectRatioDelegate), EventData_Menu_ToggleAspectRatio::sk_EventType);
}

//=====================================================================================================================
// Delegates
//=====================================================================================================================

void HumanView::NewHUDElementDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_New_HUD_Element> pCastEventData = static_pointer_cast<EventData_New_HUD_Element>(pEventData);
    if (m_pHUD)
    {
        m_pHUD->AddHUDElement(pCastEventData->GetHUDKey(), pCastEventData->GetHUDElement());
    }
    else
    {
        LOG_ERROR("HUD is unitialized");
    }
}

void HumanView::ScoreUpdatedDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Updated_Score> pCastEventData = static_pointer_cast<EventData_Updated_Score>(pEventData);
    if (m_pHUD)
    {
        m_pHUD->UpdateScore(pCastEventData->GetNewScore());
        if (!pCastEventData->IsInitialScore())
        {
            if ((pCastEventData->GetOldScore() / 1000000) != (pCastEventData->GetNewScore() / 1000000))
            {
                shared_ptr<EventData_New_Life> pEvent(new EventData_New_Life(pCastEventData->GetActorId(), 1));
                IEventMgr::Get()->VQueueEvent(pEvent);

                // Play new life sound
                SoundInfo soundInfo(SOUND_GAME_EXTRA_LIFE);
                IEventMgr::Get()->VTriggerEvent(IEventDataPtr(
                    new EventData_Request_Play_Sound(soundInfo)));
            }
        }
    }
    else
    {
        LOG_ERROR("HUD is unitialized");
    }
}

void HumanView::LivesUpdatedDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Updated_Lives> pCastEventData = static_pointer_cast<EventData_Updated_Lives>(pEventData);
    if (m_pHUD)
    {
        m_pHUD->UpdateLives(pCastEventData->GetNewLivesCount());
    }
    else
    {
        LOG_ERROR("HUD is unitialized");
    }
}

void HumanView::HealthUpdatedDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Updated_Health> pCastEventData = static_pointer_cast<EventData_Updated_Health>(pEventData);
    if (m_pHUD)
    {
        m_pHUD->UpdateHealth(max(0, pCastEventData->GetNewHealth()));

        // Haptic feedback on damage (health decreased, not initial health set)
        if (!pCastEventData->IsInitialHealth() &&
            pCastEventData->GetNewHealth() < pCastEventData->GetOldHealth())
        {
            HapticFeedback::Trigger(HapticPreset::Damage);
        }
    }
    else
    {
        LOG_ERROR("HUD is unitialized");
    }
}

void HumanView::AmmoUpdatedDelegate(IEventDataPtr pEventData)
{
    if (m_pHUD)
    {
        shared_ptr<EventData_Updated_Ammo> pCastEventData = static_pointer_cast<EventData_Updated_Ammo>(pEventData);

        // Validate ammo type first
        if (pCastEventData->GetAmmoType() < AmmoType_Pistol || pCastEventData->GetAmmoType() >= AmmoType_Max)
        {
            LOG_ERROR("Unknown ammo type: " + ToStr(pCastEventData->GetAmmoType()));
            return;
        }

        // TODO: This should be more generic
        if ((pCastEventData->GetAmmoType() == AmmoType_Pistol && m_pHUD->IsElementVisible("pistol")) ||
            (pCastEventData->GetAmmoType() == AmmoType_Magic && m_pHUD->IsElementVisible("magic")) ||
            (pCastEventData->GetAmmoType() == AmmoType_Dynamite && m_pHUD->IsElementVisible("dynamite")))
        {
            m_pHUD->UpdateAmmo(pCastEventData->GetAmmoCount());
        }
    }
    else
    {
        LOG_ERROR("HUD is unitialized");
    }
}

void HumanView::AmmoTypeUpdatedDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Updated_Ammo_Type> pCastEventData = static_pointer_cast<EventData_Updated_Ammo_Type>(pEventData);
    if (pCastEventData->GetAmmoType() < AmmoType_Pistol || pCastEventData->GetAmmoType() >= AmmoType_Max)
    {
        LOG_ERROR("Unknown ammo type: " + ToStr(pCastEventData->GetAmmoType()));
        return;
    }

    if (m_pHUD)
    {
        // TODO: Redo this to be more general
        m_pHUD->SetElementVisible("pistol", false);
        m_pHUD->SetElementVisible("magic", false);
        m_pHUD->SetElementVisible("dynamite", false);

        if (pCastEventData->GetAmmoType() == AmmoType_Pistol) { m_pHUD->SetElementVisible("pistol", true); }
        else if (pCastEventData->GetAmmoType() == AmmoType_Magic) { m_pHUD->SetElementVisible("magic", true); }
        else if (pCastEventData->GetAmmoType() == AmmoType_Dynamite) { m_pHUD->SetElementVisible("dynamite", true); }

        // Play weapon select sound
        SoundInfo selectSound("/GAME/SOUNDS/SELECT.WAV");
        selectSound.soundVolume = 100;
        shared_ptr<EventData_Request_Play_Sound> pSoundEvent(new EventData_Request_Play_Sound(selectSound));
        IEventMgr::Get()->VTriggerEvent(pSoundEvent);
    }
    else
    {
        LOG_ERROR("HUD is unitialized");
    }
}

void HumanView::PowerupUpdatedTimeDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Updated_Powerup_Time> pCastEventData = static_pointer_cast<EventData_Updated_Powerup_Time>(pEventData);
    if (m_pHUD)
    {
        m_pHUD->UpdateStopwatchTime(pCastEventData->GetSecondsRemaining());
    }
    else
    {
        LOG_ERROR("HUD is unitialized");
    }
}


void HumanView::PowerupUpdatedStatusDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Updated_Powerup_Status> pCastEventData = static_pointer_cast<EventData_Updated_Powerup_Status>(pEventData);
    if (m_pHUD)
    {
        bool hadPowerup = m_pHUD->IsElementVisible("stopwatch");

        if (!m_pHUD->SetElementVisible("stopwatch", !pCastEventData->IsPowerupFinished()))
        {
            LOG_ERROR("Could not set visibility to HUD element \"stopwatch\"");
        }

        if (!hadPowerup && m_pHUD->IsElementVisible("stopwatch"))
        {
            // Acquired powerup
            SoundInfo soundInfo("/GAME/MUSIC/POWERUP.XMI");
            soundInfo.isMusic = true;
            soundInfo.loops = -1;
            IEventMgr::Get()->VTriggerEvent(IEventDataPtr(
                new EventData_Request_Play_Sound(soundInfo)));

            if (pCastEventData->GetPowerupType() == PowerupType_Invisibility)
            {

            }
        }
        else if (hadPowerup && !m_pHUD->IsElementVisible("stopwatch"))
        {
            // Lost powerup
            assert(!m_CurrentLevelMusic.empty());
            SoundInfo soundInfo(m_CurrentLevelMusic);
            soundInfo.isMusic = true;
            soundInfo.loops = -1;
            IEventMgr::Get()->VTriggerEvent(IEventDataPtr(
                new EventData_Request_Play_Sound(soundInfo)));
        }
    }
    else
    {
        LOG_ERROR("HUD is unitialized");
    }
}

#include <cmath>
// TODO: Handle somehow volume of specific track
// Mix_VolumeChunk for sound
// Music has only 1 channel as far as I know so setting volume for music globally should be fine
void HumanView::RequestPlaySoundDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Request_Play_Sound> pCastEventData = static_pointer_cast<EventData_Request_Play_Sound>(pEventData);
    if (pCastEventData)
    {
        const SoundInfo* pSoundInfo = pCastEventData->GetSoundInfo();

        if ((pSoundInfo->soundToPlay.empty()) || (pSoundInfo->soundToPlay == "/GAME/SOUNDS/NULL.WAV"))
        {
            return;
        }

        if (pSoundInfo->isMusic) // Background music - instrumental
        {
#ifdef __EMSCRIPTEN__
            // Level/boss music are .XMI (XMIDI) files the browser can't decode. We
            // convert them to standard MIDI in-engine (libwap's WAP_XmiToMidiFromData,
            // same path desktop uses) and hand the raw MIDI bytes to the JS soundfont
            // synth (spessasynth). This means the repo ships NO game music — the XMI
            // comes from the user's own CLAW.REZ upload and is converted at runtime.
            // WAV music (MENUBED.WAV) falls through to the AudioWorklet below.
            {
                const std::string& path = pSoundInfo->soundToPlay;
                bool isXmi = path.size() >= 4 &&
                    (path.compare(path.size() - 4, 4, ".XMI") == 0 ||
                     path.compare(path.size() - 4, 4, ".xmi") == 0);
                if (isXmi)
                {
                    shared_ptr<MidiFile> pMidiFile = MidiResourceLoader::LoadAndReturnMidiFile(path.c_str());
                    if (pMidiFile && pMidiFile->data && pMidiFile->size > 0)
                    {
                        // Copy the converted MIDI bytes out of the WASM heap here (HEAPU8
                        // is in scope inside EM_ASM) and hand a Uint8Array to the player.
                        EM_ASM({
                            if (window.playLevelMidiBuffer) {
                                var bytes = HEAPU8.slice($0, $0 + $1);
                                window.playLevelMidiBuffer(bytes);
                            }
                        }, pMidiFile->data, (int)pMidiFile->size);
                    }
                    else
                    {
                        LOG_ERROR("Failed to convert XMI to MIDI: " + path);
                    }
                    return;
                }
            }
            // On WASM, WAV music (like MENUBED.WAV) is handled by the AudioWorklet;
            // fall through to the WAV path which routes it to window.musicSource.
#else
            // Desktop: load MIDI files for music
            shared_ptr<MidiFile> pMidiFile = MidiResourceLoader::LoadAndReturnMidiFile(pSoundInfo->soundToPlay.c_str());
            assert(pMidiFile != nullptr);

            g_pApp->GetAudio()->PlayMusic(pMidiFile->data, pMidiFile->size, pSoundInfo->loops != 0);
            return;
#endif
        }

        // Handle WAV files (including music files on WASM like MENUBED.WAV)
        {
            SoundProperties soundProperties;
            soundProperties.volume = pSoundInfo->soundVolume;
            soundProperties.loops = pSoundInfo->loops;

            Point soundSourcePos = pSoundInfo->soundSourcePosition;
            if (pSoundInfo->setPositionEffect)
            {
                assert(!soundSourcePos.IsZeroXY());
            }

            if (pSoundInfo->setDistanceEffect)
            {
                /*assert(!soundSourcePos.IsZeroXY());
                Point soundDistanceDelta = m_pCamera->GetCenterPosition() - soundSourcePos;
                float length = soundDistanceDelta.Length();
                float distanceRatio = length / (m_pCamera->GetWidth() / 2);
                int sdlDistance = min(distanceRatio * 255, (float)255);
                LOG("SDL DISTANCE: " + ToStr(sdlDistance));*/
            }

            bool play = true;
            if (!soundSourcePos.IsZeroXY())
            {
                const float paddingPx = 150.0f;
                const float paddingRatio = paddingPx / (float)m_pCamera->GetWidth();
                if (m_pCamera->IntersectsWithPoint(soundSourcePos, 1.0f + paddingRatio))
                {
                    if (pSoundInfo->setDistanceEffect)
                    {
                        Point soundDistanceDelta = m_pCamera->GetCenterPosition() - soundSourcePos;
                        double length = soundDistanceDelta.Length();

                        float distanceRatio = length / ((m_pCamera->GetWidth() / 2) * (1.0f + paddingRatio));
                        //float distanceRatio = length / pSoundInfo->maxHearDistance;
                        int sdlDistance = min(distanceRatio * 150, (float)150);
                        /*LOG("SDL DISTANCE: " + ToStr(sdlDistance));
                        LOG("Length: " + ToStr(length));*/
                        soundProperties.distance = sdlDistance;

                        if (pSoundInfo->setPositionEffect)
                        {
                            double dot = soundDistanceDelta.y;
                            double det = soundDistanceDelta.x;
                            double angle = std::atan2(det, dot);
                            angle *= 180 / M_PI;
                            angle -= 180;

                            if (angle < 0) angle = fabs(angle) + 180;

                            soundProperties.angle = angle;
                        }
                    }

                    /*LOG("CenterPosition: " + m_pCamera->GetCenterPosition().ToString());
                    LOG("SoundSourcePos: " + soundSourcePos.ToString());*/
                } else {
                    play = false;
                }
            }

            if (play)
            {
#ifdef __EMSCRIPTEN__
                // For WASM, use the new method that accepts the original path
                shared_ptr<Mix_Chunk> pSound = WavResourceLoader::LoadAndReturnSound(pSoundInfo->soundToPlay.c_str());
                assert(pSound != nullptr);
                if (pSound && pSound->abuf) {
                    float volume = (static_cast<float>(soundProperties.volume) / 100.0f);
                    g_pApp->GetAudio()->GetAudioSystem()->PlaySoundWithPath(pSoundInfo->soundToPlay, (const char*)pSound->abuf, pSound->alen, volume, soundProperties.loops);
                }
#else
                // For native builds, use the original method
                shared_ptr<Mix_Chunk> pSound = WavResourceLoader::LoadAndReturnSound(pSoundInfo->soundToPlay.c_str());
                assert(pSound != nullptr);
                g_pApp->GetAudio()->PlaySound(pSound.get(), soundProperties);
#endif
            }
        }
    }
}

void HumanView::RequestResetLevelDelegate(IEventDataPtr pEventData)
{
    // This event actually has nothing but the information that someone requested level reset
    shared_ptr<EventData_Request_Reset_Level> pCastEventData = 
        static_pointer_cast<EventData_Request_Reset_Level>(pEventData);

    // Reset Graphical representation of level
    m_ScreenElements.clear();

    m_pScene.reset(new ScreenElementScene(g_pApp->GetRenderer()));
    //m_pCamera.reset(new CameraNode(Point(0, 0), 0, 0));
    m_pHUD.reset(new ScreenElementHUD());
    m_pScene->AddChild(INVALID_ACTOR_ID, m_pCamera);
    m_pScene->SetCamera(m_pCamera);
    //m_pCamera->SetSize(g_pApp->GetWindowSize().x, g_pApp->GetWindowSize().y);

    g_pApp->GetGameLogic()->VResetLevel();
}

void HumanView::LoadGameDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Menu_LoadGame> pCastEventData =
        static_pointer_cast<EventData_Menu_LoadGame>(pEventData);
    
    if (pCastEventData)
    {
        bool isNewGame = pCastEventData->GetIsNewGame();
        int levelNumber = pCastEventData->GetLevelNumber();
        int checkpointNumber = pCastEventData->GetCheckpointNumber();

        // Reset Graphical representation of level
        m_ScreenElements.clear();
        m_pMenu.reset();
        m_pScene.reset(new ScreenElementScene(g_pApp->GetRenderer()));
        m_pHUD.reset(new ScreenElementHUD());
        m_pScene->AddChild(INVALID_ACTOR_ID, m_pCamera);
        m_pScene->SetCamera(m_pCamera);

        // Go to menu after finishing last implemented level
        if (levelNumber > g_pApp->GetDebugOptions()->lastImplementedLevel)
        {
            IEventMgr::Get()->VQueueEvent(IEventDataPtr(new EventData_Enter_Menu()));
        }
        else
        {
            shared_ptr<LevelData> pLevelData(new LevelData(levelNumber, isNewGame, checkpointNumber));
            g_pApp->GetGameLogic()->SetLevelData(pLevelData);

            g_pApp->GetGameLogic()->VChangeState(GameState_LoadingLevel);
        }
    }
}

void HumanView::EnterMenuDelegate(IEventDataPtr pEventData)
{
    if (g_pApp->GetGameLogic()->GetGameState() == GameState_Menu)
    {
        LOG_WARNING("Already in menu state. Skipping.");
        return;
    }

    m_ScreenElements.clear();
    m_pScene.reset(new ScreenElementScene(g_pApp->GetRenderer()));
    m_pHUD.reset();
    m_pIngameMenu.reset();
    m_pGameOverMenu.reset();
    m_pCamera->SetParent(nullptr);

    g_pApp->GetAudio()->StopAllSounds();
    //g_pApp->GetGameLogic()->UnloadLevel();

    g_pApp->GetGameLogic()->VChangeState(GameState_LoadingMenu);
}

void HumanView::FinishedLevelDelegate(IEventDataPtr pEventData)
{
    
}

void HumanView::ActorEnteredBossAreaDelegate(IEventDataPtr pEventData)
{
    m_pHUD->SetElementVisible("bossbar", true);

    assert(g_pApp->GetGameLogic()->GetCurrentLevelData() != nullptr);
    int currentLevel = g_pApp->GetGameLogic()->GetCurrentLevelData()->GetLevelNumber();

    std::string bossMusicPath = "LEVEL" + ToStr(currentLevel) + "/MUSIC/BOSS.XMI";

    SoundInfo soundInfo(bossMusicPath);
    soundInfo.isMusic = true;
    soundInfo.loops = -1;
    //soundInfo.soundVolume = g_pApp->GetGameConfig()->musicVolume * 3;
    g_pApp->GetAudio()->SetMusicVolume(g_pApp->GetGameConfig()->musicVolume);
    IEventMgr::Get()->VTriggerEvent(IEventDataPtr(new EventData_Request_Play_Sound(soundInfo)));
}

void HumanView::BossFightEndedDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Boss_Fight_Ended> pCastEventData =
        static_pointer_cast<EventData_Boss_Fight_Ended>(pEventData);

    if (!pCastEventData->GetIsBossDead())
    {
        SoundInfo soundInfo(m_CurrentLevelMusic);
        soundInfo.isMusic = true;
        soundInfo.loops = -1;
        //soundInfo.soundVolume = g_pApp->GetGameConfig()->musicVolume;
        g_pApp->GetAudio()->SetMusicVolume(g_pApp->GetGameConfig()->musicVolume);
        IEventMgr::Get()->VTriggerEvent(IEventDataPtr(new EventData_Request_Play_Sound(soundInfo)));
    }

    m_pHUD->SetElementVisible("bossbar", false);

    // Does music go back to original level one once the boss is defeated ?
    /*SoundInfo soundInfo(m_CurrentLevelMusic);
    soundInfo.isMusic = true;
    soundInfo.loops = -1;
    //soundInfo.soundVolume = g_pApp->GetGameConfig()->musicVolume;
    g_pApp->GetAudio()->SetMusicVolume(g_pApp->GetGameConfig()->musicVolume / 3);
    IEventMgr::Get()->VTriggerEvent(IEventDataPtr(new EventData_Request_Play_Sound(soundInfo)));*/
}

void HumanView::SetVolumeDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Set_Volume> pCastEventData =
        static_pointer_cast<EventData_Set_Volume>(pEventData);

    if (pCastEventData)
    {
        if (pCastEventData->GetIsMusicVolume())
        {
            if (pCastEventData->GetIsDelta())
            {
                int currentVolume = g_pApp->GetAudio()->GetMusicVolume();
                int deltaVolume = pCastEventData->GetVolume();
                int newVolume = currentVolume + deltaVolume;
                
                LOG("MUSIC VOLUME DEBUG: current=" + ToStr(currentVolume) + 
                    ", delta=" + ToStr(deltaVolume) + 
                    ", new=" + ToStr(newVolume));
                
                // Clamp to 0-100 range
                newVolume = max(0, min(100, newVolume));
                
                LOG("MUSIC VOLUME DEBUG: after clamp=" + ToStr(newVolume));
                
                g_pApp->GetAudio()->SetMusicVolume(newVolume);
            }
            else
            {
                LOG("MUSIC VOLUME DEBUG: absolute value=" + ToStr(pCastEventData->GetVolume()));
                g_pApp->GetAudio()->SetMusicVolume(pCastEventData->GetVolume());
            }
        }
        else
        {
            if (pCastEventData->GetIsDelta())
            {
                int currentVolume = g_pApp->GetAudio()->GetSoundVolume();
                int deltaVolume = pCastEventData->GetVolume();
                int newVolume = currentVolume + deltaVolume;
                
                LOG("SOUND VOLUME DEBUG: current=" + ToStr(currentVolume) + 
                    ", delta=" + ToStr(deltaVolume) + 
                    ", new=" + ToStr(newVolume));
                
                // Clamp to 0-100 range
                newVolume = max(0, min(100, newVolume));
                
                LOG("SOUND VOLUME DEBUG: after clamp=" + ToStr(newVolume));
                
                g_pApp->GetAudio()->SetSoundVolume(newVolume);
            }
            else
            {
                LOG("SOUND VOLUME DEBUG: absolute value=" + ToStr(pCastEventData->GetVolume()));
                g_pApp->GetAudio()->SetSoundVolume(pCastEventData->GetVolume());
            }
        }
    }
}

void HumanView::SoundEnabledChangedDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Sound_Enabled_Changed> pCastEventData =
        static_pointer_cast<EventData_Sound_Enabled_Changed>(pEventData);

    if (pCastEventData)
    {
        if (pCastEventData->GetIsMusic())
        {
            g_pApp->GetAudio()->SetMusicActive(pCastEventData->GetIsEnabled());
        }
        else
        {
            g_pApp->GetAudio()->SetSoundActive(pCastEventData->GetIsEnabled());
        }
    }
}

void HumanView::ClawDiedDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Claw_Died> pCastEventData =
        static_pointer_cast<EventData_Claw_Died>(pEventData);

    // Strong haptic feedback on death
    HapticFeedback::Trigger(HapticPreset::Death);

    if (pCastEventData->GetRemainingLives() < 0)
    {
        TiXmlElement* pXmlGameOverMenuRoot = XmlResourceLoader::LoadAndReturnRootXmlElement("GAME_OVER_MENU.XML");
        assert(pXmlGameOverMenuRoot != NULL);

        // Track as a member so GetActiveMenu()/IsMenuActive() recognize the
        // game-over screen — otherwise the touch overlay never switches to menu
        // mode and touch users can't leave the game-over screen.
        m_pGameOverMenu.reset(new ScreenElementMenu(g_pApp->GetRenderer()));
        DO_AND_CHECK(m_pGameOverMenu->Initialize(pXmlGameOverMenuRoot));

        m_ScreenElements.push_back(m_pGameOverMenu);
        m_pGameOverMenu->VSetVisible(true);

        IEventMgr::Get()->VAbortAllEvents();
    }
    else
    {
        StrongProcessPtr pDeathProcess(
            new DeathFadeInOutProcess(pCastEventData->GetDeathPosition(), 1450, 1450, 0, 0));
        m_pProcessMgr->AttachProcess(pDeathProcess);
        // Needs to be called here
        pDeathProcess->VOnInit();
    }
}

void HumanView::TeleportActorDelegate(IEventDataPtr pEventData)
{
    shared_ptr<EventData_Teleport_Actor> pCastEventData =
        static_pointer_cast<EventData_Teleport_Actor>(pEventData);

    if (pCastEventData->GetHasScreenSfx())
    {
        StrongProcessPtr pTeleportSfxProcess(
            new TeleportFadeInOutProcess(1150, 1150));
        m_pProcessMgr->AttachProcess(pTeleportSfxProcess);
        // Needs to be called here
        pTeleportSfxProcess->VOnInit();
    }
}

void HumanView::IngameMenuEndGameDelegate(IEventDataPtr pEventData)
{
    IEventMgr::Get()->VQueueEvent(IEventDataPtr(new EventData_Enter_Menu()));
}

void HumanView::ResetSaveProgressDelegate(IEventDataPtr pEventData)
{
#ifdef __EMSCRIPTEN__
    SaveBridge::DeleteSaveData();
#endif

    g_pApp->GetGameLogic()->GetGameSaveMgr()->ResetToNewGame();

    IEventMgr::Get()->VQueueEvent(IEventDataPtr(
        new EventData_Menu_SwitchPage("MenuPage_SinglePlayer_NewGame")));
}

void HumanView::ExportSaveDataDelegate(IEventDataPtr pEventData)
{
#ifdef __EMSCRIPTEN__
    EM_ASM({ window.exportSaveData(); });
#endif
}

void HumanView::ImportSaveDataDelegate(IEventDataPtr pEventData)
{
#ifdef __EMSCRIPTEN__
    EM_ASM({ window.importSaveData(); });
#endif
}

void HumanView::ResetSaveProgressFromManageSavesDelegate(IEventDataPtr pEventData)
{
#ifdef __EMSCRIPTEN__
    SaveBridge::DeleteSaveData();
#endif

    g_pApp->GetGameLogic()->GetGameSaveMgr()->ResetToNewGame();

    IEventMgr::Get()->VQueueEvent(IEventDataPtr(
        new EventData_Menu_SwitchPage("MenuPage_SinglePlayer_SaveData")));
}

void HumanView::StartNewGameDelegate(IEventDataPtr pEventData)
{
    IEventMgr::Get()->VQueueEvent(IEventDataPtr(
        new EventData_Menu_SwitchPage("MenuPage_SinglePlayer_NewGame")));
}

void HumanView::ToggleFullscreenDelegate(IEventDataPtr pEventData)
{
#ifdef __EMSCRIPTEN__
    EM_ASM({ window.toggleFullscreen(); });
#endif
}

void HumanView::ToggleAspectRatioDelegate(IEventDataPtr pEventData)
{
#ifdef __EMSCRIPTEN__
    EM_ASM({ window.toggleAspectRatio(); });
#endif
}

//=================================================================================================
// 
// class SpecialEffectProcess
//
//=================================================================================================

void SpecialEffectProcess::VRestoreStates()
{
    if (g_pApp && g_pApp->GetGameLogic())
    {
        g_pApp->GetGameLogic()->SetRunning(true);
    }
    if (g_pApp && g_pApp->GetHumanView())
    {
        g_pApp->GetHumanView()->SetPostponeRenderPresent(false);
        g_pApp->GetHumanView()->SetRendering(true);
    }
}

//=================================================================================================
// 
// class DeathFadeInOutProcess
//
//=================================================================================================

DeathFadeInOutProcess::DeathFadeInOutProcess(Point epicenter, int fadeInDuration, int fadeOutDuration, int startDelay, int endDelay)
    :
    SpecialEffectProcess(),
    m_Epicenter(epicenter),
    m_FadeInDuration(fadeInDuration),
    m_FadeOutDuration(fadeOutDuration),
    m_StartDelay(startDelay),
    m_EndDelay(endDelay),
    m_DeathFadeState(DeathFadeState_Started),
    m_CurrentTime(0)
{
    m_Epicenter.Set(epicenter.x, epicenter.y);
}

DeathFadeInOutProcess::~DeathFadeInOutProcess()
{

}

void DeathFadeInOutProcess::VOnInit()
{
    Process::VOnInit();

    assert(g_pApp);
    assert(g_pApp->GetGameLogic());
    assert(g_pApp->GetHumanView());
    assert(g_pApp->GetHumanView()->GetCamera());

    // Recalc epicenter to screen-local coordinates
    Point windowSize = g_pApp->GetWindowSizeScaled();
    shared_ptr<CameraNode> pCamera = g_pApp->GetHumanView()->GetCamera();
    Point cameraPos = pCamera->GetPosition();

    m_Epicenter.Set(m_Epicenter.x - cameraPos.x, m_Epicenter.y - cameraPos.y);

    // Apply scale
    Point scale = g_pApp->GetScale();
    m_Epicenter.Set(m_Epicenter.x / scale.x, m_Epicenter.y / scale.y);

    // Stop game logic update during fade in/out
    g_pApp->GetGameLogic()->SetRunning(false);

    // Also we will render as we want to
    g_pApp->GetHumanView()->SetRendering(false);
    g_pApp->GetHumanView()->SetPostponeRenderPresent(true);

    // Calculate graphics fade speed
    m_FadeInSpeed.x = (windowSize.x / (double)m_FadeInDuration) / 2.0;
    m_FadeInSpeed.y = (windowSize.y / (double)m_FadeInDuration) / 2.0;

    m_FadeOutSpeed.x = (windowSize.x / (double)m_FadeOutDuration) / 2.0;
    m_FadeOutSpeed.y = (windowSize.y / (double)m_FadeOutDuration) / 2.0;
}

void DeathFadeInOutProcess::VOnUpdate(uint32 msDiff)
{
    m_CurrentTime += msDiff;

    switch (m_DeathFadeState)
    {
        case DeathFadeState_Started:
        {
            if (m_CurrentTime >= m_StartDelay)
            {
                SoundInfo soundInfo(SOUND_GAME_DEATH_FADE_IN_SOUND);
                IEventMgr::Get()->VTriggerEvent(IEventDataPtr(
                    new EventData_Request_Play_Sound(soundInfo)));

                m_CurrentTime = 0;
                m_DeathFadeState = DeathFadeState_FadingIn;
            }
            break;
        }

        case DeathFadeState_FadingIn:
        {
            if (m_CurrentTime >= m_FadeInDuration)
            {
                SoundInfo soundInfo(SOUND_GAME_DEATH_FADE_OUT_SOUND);
                IEventMgr::Get()->VTriggerEvent(IEventDataPtr(
                    new EventData_Request_Play_Sound(soundInfo)));

                g_pApp->GetHumanView()->SetRendering(true);
                m_CurrentTime = 0;
                m_DeathFadeState = DeathFadeState_FadingOut;
            }
            break;
        }

        case DeathFadeState_FadingOut:
        {
            if (m_CurrentTime >= m_FadeOutDuration)
            {
                m_CurrentTime = 0;
                m_DeathFadeState = DeathFadeState_Ended;
            }
            break;
        }

        case DeathFadeState_Ended:
        {
            if (m_CurrentTime >= m_EndDelay)
            {
                Succeed();

                // This should not be here, since it does not know that Claw died here...
                StrongActorPtr pClaw = g_pApp->GetGameLogic()->GetClawActor();
                assert(pClaw != nullptr);

                IEventMgr::Get()->VQueueEvent(IEventDataPtr(new EventData_Claw_Respawned(pClaw->GetGUID())));
            }
            break;
        }
        default:
            LOG_ERROR("Unknown DeathFadeState: " + ToStr((int)m_DeathFadeState));
            break;
    }

    //LOG("State: " + ToStr((int)m_DeathFadeState));

    VRender(msDiff);
}

void DeathFadeInOutProcess::VRender(uint32 msDiff)
{
    RenderBackend* pRenderer = g_pApp->GetRenderer();

    Point windowSize = g_pApp->GetWindowSizeScaled();
    
    /*g_pApp->GetHumanView()->SetRendering(true);
    g_pApp->GetHumanView()->VOnRender(msDiff);
    g_pApp->GetHumanView()->SetRendering(false);*/

    // Render fade in/outs according to current state
    int referenceTime = 0;
    Point *fadeSpeed = &m_FadeInSpeed;
    if (m_DeathFadeState == DeathFadeState_FadingIn)
    {
        referenceTime = m_CurrentTime;
    }
    else if (m_DeathFadeState == DeathFadeState_FadingOut)
    {
        referenceTime = m_FadeOutDuration - m_CurrentTime;
        fadeSpeed = &m_FadeOutSpeed;
    }

    // Left -> right rect
    int currentWidth = (int)((double)referenceTime * fadeSpeed->x);
    //LOG("Current width: " + ToStr(currentWidth));
    SDL_Rect leftRect = { 0, 0, currentWidth, (int)windowSize.y };
    RBTexture pLeftRectTexture = Util::CreateSDLTextureRect(leftRect.w, leftRect.h, COLOR_BLACK, pRenderer);
    pRenderer->Copy(pLeftRectTexture, NULL, RBRectFrom(leftRect), RBFlip::None);

    // Right -> left rect
    SDL_Rect rightRect = { (int)windowSize.x - currentWidth , 0, currentWidth, (int)windowSize.y };
    RBTexture pRightRectTexture = Util::CreateSDLTextureRect(rightRect.w, rightRect.h, COLOR_BLACK, pRenderer);
    pRenderer->Copy(pRightRectTexture, NULL, RBRectFrom(rightRect), RBFlip::None);

    int currentHeight = (int)((double)referenceTime * fadeSpeed->y);
    // Top -> Down
    SDL_Rect topRect = { 0, 0, (int)windowSize.x, currentHeight };
    RBTexture pTopTexture = Util::CreateSDLTextureRect(topRect.w, topRect.h, COLOR_BLACK, pRenderer);
    pRenderer->Copy(pTopTexture, NULL, RBRectFrom(topRect), RBFlip::None);

    // Down -> Top
    SDL_Rect bottomRect = { 0, (int)windowSize.y - currentHeight, (int)windowSize.x, currentHeight };
    RBTexture pBottomTexture = Util::CreateSDLTextureRect(bottomRect.w, bottomRect.h, COLOR_BLACK, pRenderer);
    pRenderer->Copy(pBottomTexture, NULL, RBRectFrom(bottomRect), RBFlip::None);

    pRenderer->DestroyTexture(pLeftRectTexture);
    pRenderer->DestroyTexture(pRightRectTexture);
    pRenderer->DestroyTexture(pTopTexture);
    pRenderer->DestroyTexture(pBottomTexture);

    Util::RenderForcePresent(pRenderer);
}

//=================================================================================================
// 
// class FadingLine - helper that represents line on the screen that is fading in or out
//
//=================================================================================================

FadingLine::FadingLine(int length, Point fragmentSize, int fadeDelay, int fadeDuration, bool isFadingIn)
    :
    m_Length(length),
    m_FragmentSize(fragmentSize),
    m_FadeDelay(fadeDelay),
    m_FadeDuration(fadeDuration),
    m_bIsFadingIn(isFadingIn),
    m_CurrentTime(0),
    m_SingleFragmentFadeTime(0),
    m_bIsActive(false),
    m_bIsDone(false),
    m_FragmentCount(0)
{
    m_FragmentCount = (length / (int)fragmentSize.x) + 1;
    m_SingleFragmentFadeTime = fadeDuration / m_FragmentCount;
    m_pPrimeSearch.reset(new PrimeSearch(m_FragmentCount));

    for (int fragIdx = 0; fragIdx < m_FragmentCount; fragIdx++)
    {
        m_FadedFragments.push_back(!m_bIsFadingIn);
    }

    LOG("length: " + ToStr(m_Length) + ", fadeDelay: " + ToStr(m_FadeDelay) + 
        ", fadeDuration: " + ToStr(m_FadeDuration) + ", fragmentCount: " + ToStr(m_FragmentCount) + 
        ", isFadingIn: " + ToStr(m_bIsFadingIn));
}

FadingLine::~FadingLine()
{

}

void FadingLine::Update(uint32 msDiff)
{
    if (m_bIsDone)
    {
        return;
    }

    m_CurrentTime += msDiff;
    if (!m_bIsActive)
    {
        if (m_CurrentTime >= m_FadeDelay)
        {
            m_bIsActive = true;
            //m_CurrentTime = m_CurrentTime - m_FadeDelay;
            LOG("Activated");
            m_CurrentTime = 0;
        }
        else
        {
            return;
        }
    }

    if (m_CurrentTime >= m_SingleFragmentFadeTime)
    {
        // TODO: Handle possible overflow
        //m_CurrentTime -= m_SingleFragmentFadeTime;
        m_CurrentTime = 0;
        int fadedElemIdx = m_pPrimeSearch->GetNext();
        if (fadedElemIdx == -1)
        {
            m_bIsDone = true;
            return;
        }

        m_FadedFragments[fadedElemIdx] = m_bIsFadingIn;
    }
}

void FadingLine::Reset(int fadeDelay, bool isFadingIn)
{
    m_bIsActive = false;
    m_bIsDone = false;
    m_bIsFadingIn = isFadingIn;
    m_FadeDelay = fadeDelay;

    m_FadedFragments.clear();
    for (int fragIdx = 0; fragIdx < m_FragmentCount; fragIdx++)
    {
        m_FadedFragments.push_back(!m_bIsFadingIn);
    }

    m_pPrimeSearch.reset(new PrimeSearch(m_FragmentCount));
}

void FadingLine::Render(RenderBackend* pRenderer, RBTexture pFragmentTexture, Point& lineOffset, bool asRow)
{
    assert(pRenderer != NULL);
    assert(pFragmentTexture != 0);

    int fragIdx = 0;
    for (bool shouldRender : m_FadedFragments)
    {
        if (!shouldRender)
        {
            fragIdx++;
            //LOG("Should NOT render");
            continue;
        }
        else
        {
            //LOG("Should render")
        }

        SDL_Rect renderRect;
        renderRect.w = (int)m_FragmentSize.x;
        renderRect.y = (int)m_FragmentSize.y;
        if (asRow)
        {
            renderRect.x = (int)lineOffset.x + fragIdx * (int)m_FragmentSize.x;
            renderRect.y = (int)lineOffset.y;
        }
        else
        {
            renderRect.x = (int)lineOffset.x;
            renderRect.y = (int)lineOffset.y + fragIdx * (int)m_FragmentSize.y;
        }

        pRenderer->Copy(pFragmentTexture, NULL, RBRectFrom(renderRect), RBFlip::None);

        fragIdx++;
    }
}

//=================================================================================================
// 
// class TeleportFadeInOutProcess
//
//=================================================================================================

TeleportFadeInOutProcess::TeleportFadeInOutProcess(int fadeInDuration, int fadeOutDuration)
    :
    SpecialEffectProcess(),
    m_FadeInDuration(fadeInDuration),
    m_FadeOutDuration(fadeOutDuration),
    m_TeleportState(TeleportState_FadingIn),
    m_CurrentTime(0)
{
}

TeleportFadeInOutProcess::~TeleportFadeInOutProcess()
{

}

void TeleportFadeInOutProcess::VOnInit()
{
    SpecialEffectProcess::VOnInit();

    assert(g_pApp);
    assert(g_pApp->GetGameLogic());
    assert(g_pApp->GetHumanView());
    assert(g_pApp->GetHumanView()->GetCamera());

    // Stop game logic update during fade in/out
    g_pApp->GetGameLogic()->SetRunning(false);
    g_pApp->GetHumanView()->SetPostponeRenderPresent(true);
    g_pApp->GetHumanView()->SetRendering(false);

    Point windowSize = g_pApp->GetWindowSizeScaled();

    // Calculate graphics fade speed
    m_FadeInSpeed.x = (windowSize.x / (double)m_FadeInDuration) / 2.0;
    m_FadeInSpeed.y = (windowSize.y / (double)m_FadeInDuration) / 2.0;

    m_FadeOutSpeed.x = (windowSize.x / (double)m_FadeOutDuration) / 2.0;
    m_FadeOutSpeed.y = (windowSize.y / (double)m_FadeOutDuration) / 2.0;

    /*m_FragmentSize.Set(8, 8);

    m_pFadingTexture = Util::CreateSDLTextureRect(
        (int)m_FragmentSize.x, (int)m_FragmentSize.y, COLOR_BLACK, g_pApp->GetRenderer());
    assert(m_pFadingTexture != 0);
    if (m_pFadingTexture == NULL)
    {
        LOG_ERROR("Could not create fading texture for TeleportFadeInOutProcess");
       Fail();
    }

    int numLines = (int)(windowSize.y / m_FragmentSize.y);
    int msPerLine = (m_FadeInDuration / numLines) + 1;
    for (int lineIdx = 0; lineIdx < numLines; lineIdx++)
    {
        int fadeDelay = (m_FadeInDuration - (lineIdx * msPerLine)) / 2;
        LOG("FadeDelay: " + ToStr(fadeDelay));
        shared_ptr<FadingLine> pLine(new FadingLine((int)windowSize.x, m_FragmentSize, fadeDelay, msPerLine, true));
        m_Lines.push_back(pLine);
    }*/
}

void TeleportFadeInOutProcess::VOnUpdate(uint32 msDiff)
{
    m_CurrentTime += msDiff;

    switch (m_TeleportState)
    {
        case TeleportState_FadingIn:
            /*for (shared_ptr<FadingLine> pLine : m_Lines)
            {
                pLine->Update(msDiff);
            }*/

            if (m_CurrentTime >= m_FadeInDuration)
            {
                m_CurrentTime = 0;
                m_TeleportState = TeleportState_FadingOut;
                g_pApp->GetHumanView()->SetRendering(true);

                /*for (shared_ptr<FadingLine> pLine : m_Lines)
                {
                    pLine->Reset(false);
                }*/

                //Succeed();
            }
            break;

        case TeleportState_FadingOut:
            if (m_CurrentTime >= m_FadeOutDuration)
            {
                Succeed();
            }
            break;

        default:
            LOG_ERROR("Unknown TeleportState: " + ToStr((int)m_TeleportState));
            break;
    }

    VRender(msDiff);
}

void TeleportFadeInOutProcess::VRender(uint32 msDiff)
{
    RenderBackend* pRenderer = g_pApp->GetRenderer();

    Point windowSize = g_pApp->GetWindowSizeScaled();

    // Render fade in/outs according to current state
    int referenceTime = 0;
    Point *fadeSpeed = &m_FadeInSpeed;
    if (m_TeleportState == TeleportState_FadingIn)
    {
        referenceTime = m_CurrentTime;
    }
    else if (m_TeleportState == TeleportState_FadingOut)
    {
        referenceTime = m_FadeOutDuration - m_CurrentTime;
        fadeSpeed = &m_FadeOutSpeed;
    }

    referenceTime = max(0, referenceTime);

    // Left -> right rect
    int currentWidth = (int)((double)referenceTime * fadeSpeed->x);
    //LOG("Current width: " + ToStr(currentWidth));
    SDL_Rect leftRect = { 0, 0, currentWidth, (int)windowSize.y };
    RBTexture pLeftRectTexture = Util::CreateSDLTextureRect(leftRect.w, leftRect.h, COLOR_BLACK, pRenderer);
    pRenderer->Copy(pLeftRectTexture, NULL, RBRectFrom(leftRect), RBFlip::None);

    // Right -> left rect
    SDL_Rect rightRect = { (int)windowSize.x - currentWidth, 0, currentWidth, (int)windowSize.y };
    RBTexture pRightRectTexture = Util::CreateSDLTextureRect(rightRect.w, rightRect.h, COLOR_BLACK, pRenderer);
    pRenderer->Copy(pRightRectTexture, NULL, RBRectFrom(rightRect), RBFlip::None);

    pRenderer->DestroyTexture(pLeftRectTexture);
    pRenderer->DestroyTexture(pRightRectTexture);

    Util::RenderForcePresent(pRenderer);
}