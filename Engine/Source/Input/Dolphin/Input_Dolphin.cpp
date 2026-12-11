#if PLATFORM_DOLPHIN

#include "Input/Input.h"
#include "Input/InputUtils.h"

#include "Engine.h"
#include "Log.h"
#include "Maths.h"
#include "System/System.h"


namespace
{
    // RUMBLE. The GameCube pad's motor (and the Wiimote's) is only on or off, so a strength is
    // faked by pulsing it: each frame the strength is added to an accumulator and the motor runs
    // on the frames it tips over 1 (0.5 = every other frame, 1 = always on). The motor is only
    // told when it changes between on and off.
    struct RumbleState
    {
        float mStrength = 0.0f;
        float mAccum = 0.0f;
        uint64_t mEndUs = 0; // 0 = not rumbling
        bool mMotorOn = false;
        bool mOnWiimote = false; // (the device the motor was started on, on Wii)
    };

    RumbleState sRumble[INPUT_MAX_GAMEPADS];

    void SetMotor(int32_t i, bool on)
    {
        RumbleState& r = sRumble[i];
        if (on == r.mMotorOn)
        {
            return;
        }
        r.mMotorOn = on;


        PAD_ControlMotor(i, on ? PAD_MOTOR_RUMBLE : PAD_MOTOR_STOP);
    }

    void StopRumble(int32_t i)
    {
        SetMotor(i, false);
        sRumble[i] = RumbleState();
    }

    void UpdateRumble()
    {
        uint64_t nowUs = SYS_GetTimeMicroseconds();
        for (int32_t i = 0; i < INPUT_MAX_GAMEPADS; ++i)
        {
            RumbleState& r = sRumble[i];
            if (r.mEndUs == 0)
            {
                continue;
            }
            if (nowUs >= r.mEndUs)
            {
                StopRumble(i);
                continue;
            }

            r.mAccum += r.mStrength;
            bool on = false;
            if (r.mAccum >= 1.0f)
            {
                on = true;
                r.mAccum -= 1.0f;
            }
            SetMotor(i, on);
        }
    }
}

void INP_Initialize()
{
    PAD_Init();

    InputInit();
}

void INP_Shutdown()
{
    for (int32_t i = 0; i < INPUT_MAX_GAMEPADS; ++i)
    {
        PAD_ControlMotor(i, PAD_MOTOR_STOP);
        sRumble[i] = RumbleState();
    }

    InputShutdown();
}

void INP_Update()
{
    InputAdvanceFrame();

    InputState& input = GetEngineState()->mInput;


    PADStatus pads[4];
    //PAD_ScanPads();
    PAD_Read(pads);

    for (uint32_t i = 0; i < INPUT_MAX_GAMEPADS; ++i)
    {
        input.mGamepads[i].mConnected = (pads[i].err == PAD_ERR_NONE);


        // Buttons
        input.mGamepads[i].mButtons[GAMEPAD_A] = pads[i].button & PAD_BUTTON_A;
        input.mGamepads[i].mButtons[GAMEPAD_B] = pads[i].button & PAD_BUTTON_B;
        input.mGamepads[i].mButtons[GAMEPAD_X] = pads[i].button & PAD_BUTTON_X;
        input.mGamepads[i].mButtons[GAMEPAD_Y] = pads[i].button & PAD_BUTTON_Y;
        input.mGamepads[i].mButtons[GAMEPAD_Z] = pads[i].button & PAD_TRIGGER_Z;
        input.mGamepads[i].mButtons[GAMEPAD_R1] = pads[i].button & PAD_TRIGGER_R;
        input.mGamepads[i].mButtons[GAMEPAD_L1] = pads[i].button & PAD_TRIGGER_L;
        input.mGamepads[i].mButtons[GAMEPAD_LEFT] = pads[i].button & PAD_BUTTON_LEFT;
        input.mGamepads[i].mButtons[GAMEPAD_RIGHT] = pads[i].button & PAD_BUTTON_RIGHT;
        input.mGamepads[i].mButtons[GAMEPAD_DOWN] = pads[i].button & PAD_BUTTON_DOWN;
        input.mGamepads[i].mButtons[GAMEPAD_UP] = pads[i].button & PAD_BUTTON_UP;
        input.mGamepads[i].mButtons[GAMEPAD_START] = pads[i].button & PAD_BUTTON_START;
        input.mGamepads[i].mButtons[GAMEPAD_HOME] = 0;

        // Axes
        input.mGamepads[i].mAxes[GAMEPAD_AXIS_LTHUMB_X] = glm::clamp(pads[i].stickX / 127.0f, -1.0f, 1.0f);
        input.mGamepads[i].mAxes[GAMEPAD_AXIS_LTHUMB_Y] = glm::clamp(pads[i].stickY / 127.0f, -1.0f, 1.0f);
        input.mGamepads[i].mAxes[GAMEPAD_AXIS_RTHUMB_X] = glm::clamp(pads[i].substickX / 127.0f, -1.0f, 1.0f);
        input.mGamepads[i].mAxes[GAMEPAD_AXIS_RTHUMB_Y] = glm::clamp(pads[i].substickY / 127.0f, -1.0f, 1.0f);
        input.mGamepads[i].mAxes[GAMEPAD_AXIS_LTRIGGER] = pads[i].triggerL / 255.0f;
        input.mGamepads[i].mAxes[GAMEPAD_AXIS_RTRIGGER] = pads[i].triggerR / 255.0f;
    }

    // (After the pads are read, so on Wii each one's type is known.)
    UpdateRumble();

    InputPostUpdate();
}

void INP_SetCursorPos(int32_t x, int32_t y)
{

}

void INP_ShowCursor(bool show)
{

}

void INP_LockCursor(bool lock)
{

}

void INP_TrapCursor(bool trap)
{

}

const char* INP_ShowSoftKeyboard(bool show)
{
    return nullptr;
}

bool INP_IsSoftKeyboardShown()
{
    return false;
}

void INP_SetGamepadRumble(float low, float high, float seconds, int32_t gamepadIndex)
{
    if (gamepadIndex < 0 || gamepadIndex >= INPUT_MAX_GAMEPADS)
    {
        return;
    }

    // One motor: the stronger of the two strengths drives it
    float strength = glm::max(glm::clamp(low, 0.0f, 1.0f), glm::clamp(high, 0.0f, 1.0f));
    if (!(seconds > 0.0f) || strength <= 0.0f)
    {
        StopRumble(gamepadIndex);
        return;
    }

    // The accumulator is kept, so calling this every frame keeps the pulsing even
    RumbleState& r = sRumble[gamepadIndex];
    r.mStrength = strength;
    r.mEndUs = SYS_GetTimeMicroseconds() + (uint64_t)(seconds * 1000000.0f);
}


#endif