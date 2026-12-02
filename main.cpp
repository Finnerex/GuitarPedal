#include <string.h>
#include "daisy_seed.h"
#include "util.hpp"
#include "effect.hpp"
#include "gui.hpp"
#include <stm32h7xx_hal_cortex.h>

using namespace daisy;


#define NUM_EFFECTS 9 // idk maybe the user (I) will be able to add more in the interface
Effect* effects[NUM_EFFECTS];

int cb_time;
int cb_max_time;

static void Callback(AudioHandle::InputBuffer in, AudioHandle::OutputBuffer out, size_t size)
{
    static uint32_t start = System::GetUs();
    cb_time = System::GetUs() - start;
    start = System::GetUs();

    if(cb_time > cb_max_time)
        cb_max_time = cb_time;

    for (int i = 0; i < NUM_TOGGLE_CONTROLS; i++) { // kinda has to be here, shouldnt be too slow
        buttons[i]->update();
    }

    // passthrough copy
    memcpy(out[0], in[0], size * sizeof(float));

    for (int i = 0; i < NUM_EFFECTS; i++) {
        // if (effects[i] == nullptr) continue;

        if (effects[i]->series)
            effects[i]->apply(out[0], out[0], size);
        else
            effects[i]->apply(in[0], out[0], size);
    }

}

#define CONTROLS_UPDATE_RATE 1000

RgbLed rgbLed;
Encoder encoder;
Switch backButton;

volatile int encoderMove;
volatile bool encoderPress;
volatile bool backPress;
volatile bool controlUpdateReady;

// volatile int numControlRuns = 0;

typedef struct {
    volatile int encoderMove;
    volatile bool encoderPress;
    volatile bool backPress;
} ControlData;

void ControlsTimerCallback(void* data) {

    // if (++numControlRuns < 3) {
    //     numControlRuns = 0;
    //     return;
    // }
    
    // ControlData* cd = (ControlData*) data; // local doesnt seem to work lmao

    rgbLed.Update();

    backButton.Debounce();
    ((ControlData*)data)->backPress |= backButton.RisingEdge();

    encoder.Debounce();
    ((ControlData*)data)->encoderPress |= encoder.RisingEdge();

    ((ControlData*)data)->encoderMove += encoder.Increment();

    if (!controlUpdateReady) {
        encoderPress = ((ControlData*)data)->encoderPress;
        ((ControlData*)data)->encoderPress = false;

        backPress = ((ControlData*)data)->backPress;
        ((ControlData*)data)->backPress = false;

        encoderMove = ((ControlData*)data)->encoderMove;
        ((ControlData*)data)->encoderMove = 0;

        controlUpdateReady = true;
    }

}

void ShifterTimerCallback(void* data) {

    ((PitchShifter*)data)->onTimer();

}

void draw(void);
void step(void);

Display display;

Window* currentWindow;
Window* startWindow;

TimerHandle controlsTimerHandle;
TimerHandle shifterTimerHandle;


int main(void)
{
    hw.Init();
    hw.SetAudioBlockSize(BLOCK_SIZE);
    hw.SetAudioSampleRate(SaiHandle::Config::SampleRate::SAI_48KHZ); // TODO CHANGE BACK

    if (roundf(hw.AudioSampleRate()) != SAMPLE_RATE) return 0; // for safety

    // display
    Display::Config dispCfg;
    dispCfg.driver_config.transport_config.i2c_address = 0x3C;
    dispCfg.driver_config.transport_config.i2c_config.periph = I2CHandle::Config::Peripheral::I2C_1;
    dispCfg.driver_config.transport_config.i2c_config.speed = I2CHandle::Config::Speed::I2C_400KHZ;
    dispCfg.driver_config.transport_config.i2c_config.mode = I2CHandle::Config::Mode::I2C_MASTER;
    dispCfg.driver_config.transport_config.i2c_config.pin_config.scl = seed::D11;
    dispCfg.driver_config.transport_config.i2c_config.pin_config.sda = seed::D12;
    
    display.Init(dispCfg);

    // display.Fill(false);
    // display.SetCursor(10, 10);
    // display.WriteChar('A', Font_11x18, true);
    // display.Update();

    currentWindow = &mainWindow;
    startWindow = &mainWindow;

    int bp = 0, fp = 0;

    persistentData.Init({});

    // effects (I know new is like dubious in embedded but it works for now)
    Looper* looper = new Looper(true);
    boolParams[bp++] = &looper->enabled;
    boolParams[bp++] = &looper->recordingEnabled;
    floatParams[fp++] = &looper->mix;

    Delay* delay = new Delay(true);
    boolParams[bp++] = &delay->enabled;
    floatParams[fp++] = &delay->delayAmount;

    Tuner* tuner = new Tuner(false);
    boolParams[bp++] = &tuner->enabled;
    maxFrequency = &tuner->maxFrequency;
    tunerWindow.tuner = tuner;

    Reverb* reverb = new Reverb(false);
    boolParams[bp++] = &reverb->enabled;
    floatParams[fp++] = &reverb->depth;
    floatParams[fp++] = &reverb->mix;
    floatParams[fp++] = &reverb->gain;

    Chorus* chorus = new Chorus(true, 0.01f);
    boolParams[bp++] = &chorus->enabled;
    floatParams[fp++] = &chorus->frequency; 
    floatParams[fp++] = &chorus->depth;
    floatParams[fp++] = &chorus->mix;

    BitCrusher* bitCrusher = new BitCrusher(true);
    boolParams[bp++] = &bitCrusher->enabled;
    floatParams[fp++] = &bitCrusher->amount;

    Phaser* phaser = new Phaser(true);
    boolParams[bp++] = &phaser->enabled;
    boolParams[bp++] = &phaser->daisyMode;
    floatParams[fp++] = &phaser->rate;
    floatParams[fp++] = &phaser->depth;
    floatParams[fp++] = &phaser->feedback;

    Metronome* metronome = new Metronome();
    boolParams[bp++] = &metronome->enabled;
    floatParams[fp++] = &metronome->volume;
    metronomeWindow.metronome = metronome;

    PitchShifter* shifter = new PitchShifter(false);
    boolParams[bp++] = &shifter->enabled;
    boolParams[bp++] = &shifter->daisyMode;
    boolParams[bp++] = &shifter->quantized;
    floatParams[fp++] = &shifter->amount;
    
    effects[0] = tuner;
    effects[1] = shifter;
    effects[2] = reverb;
    effects[3] = bitCrusher;
    effects[4] = delay;
    effects[5] = chorus;
    effects[6] = phaser;
    effects[7] = looper;
    effects[8] = metronome;

    char controlNameBuf[9];
    // pots
    AdcChannelConfig configs[NUM_VARIABLE_CONTROLS];
    for (int i = 0; i < NUM_VARIABLE_CONTROLS; i++) {
        potentiometers[i] = new VariableControl(&hw, &configs[i], hw.GetPin(15 + i), i);
        potentiometers[i]->parameter = nullptr;

        snprintf(controlNameBuf, 7, "Knob %d", i);

        VariableControlScrollElement* el = new VariableControlScrollElement(potentiometers[i]);
        el->subWindow = startWindow;
        strcpy(el->nameBuf, controlNameBuf);
        varControlOptions[i] = el;
    }

    hw.adc.Init(configs, NUM_VARIABLE_CONTROLS);
    hw.adc.Start();

    // buttons
    for (int i = 0; i < NUM_TOGGLE_CONTROLS; i++) {
        buttons[i] = new ToggleControl(hw.GetPin(i + 22), i);
        buttons[i]->parameter = nullptr;

        snprintf(controlNameBuf, 9, "Button %d", i);

        ToggleControlScrollElement* el = new ToggleControlScrollElement(buttons[i]);
        el->subWindow = startWindow;
        strcpy(el->nameBuf, controlNameBuf);
        toggleControlOptions[i] = el;
        
    }

    PersistentSettings& localSettings = persistentData.GetSettings();

    for (int i = 0; i < NUM_FLOAT_PARAMETERS; i++) {
        parameterOptions[i] = new ParameterScrollElement(floatParams[i]);
        floatParams[i]->control = nullptr;
        floatParams[i]->load(localSettings.floatParams[i]);
    }

    for (int i = 0; i < NUM_BOOL_PARAMETERS; i++) {
        parameterOptions[i + NUM_FLOAT_PARAMETERS] = new ParameterScrollElement(boolParams[i]);
        boolParams[i]->control = nullptr;
        boolParams[i]->load(localSettings.boolParams[i]);
    }

    ledRed.value = localSettings.ledR;
    ledGreen.value = localSettings.ledG;
    ledBlue.value = localSettings.ledB;

    metronome->bpm = localSettings.metronomeBpm;


    backButton.Init(seed::D14, 0, Switch::TYPE_MOMENTARY, Switch::POLARITY_INVERTED, Switch::PULL_UP);
    encoder.Init(seed::D4, seed::D3, seed::D5);

    rgbLed.Init(seed::D0, seed::D1, seed::D2, false);

    TimerHandle::Config controlsTimerCfg;
    controlsTimerCfg.periph = TimerHandle::Config::Peripheral::TIM_4;
    controlsTimerCfg.dir = TimerHandle::Config::CounterDir::UP;
    controlsTimerCfg.period = 0xFFFF/* System::GetPClk2Freq() * 2 / CONTROLS_UPDATE_RATE */;
    controlsTimerCfg.enable_irq = true;

    volatile ControlData cd = { 0 };

    controlsTimerHandle.Init(controlsTimerCfg);
    controlsTimerHandle.SetPrescaler(2); // makes it twice as slow
    controlsTimerHandle.SetCallback(ControlsTimerCallback, (void*)&cd);
    HAL_NVIC_SetPriority(TIM4_IRQn, 7, 0);
    controlsTimerHandle.Start();

    TimerHandle::Config shifterTimerCfg;
    shifterTimerCfg.periph = TimerHandle::Config::Peripheral::TIM_5;
    shifterTimerCfg.dir = TimerHandle::Config::CounterDir::UP;
    shifterTimerCfg.period = System::GetPClk2Freq() * 2 * SHIFTER_NEW_SAMPLES / SAMPLE_RATE; 
    shifterTimerCfg.enable_irq = true;

    shifterTimerHandle.Init(shifterTimerCfg);
    shifterTimerHandle.SetCallback(ShifterTimerCallback, shifter);
    HAL_NVIC_SetPriority(TIM5_IRQn, 6, 0); 


    hw.StartAudio(Callback);
    shifterTimerHandle.Start();


    while(true) {

        step();
        draw();

    }
}

void step(void) { // could return a bool for stopping but idk if thats needed

    for (int i = 0; i < NUM_EFFECTS; i++) {
        effects[i]->update();
    }

    // TODO: maybe merge pots and buttons because i have polymorphism now
    
    for (int i = 0; i < NUM_VARIABLE_CONTROLS; i++) {
        potentiometers[i]->update();
    }


    if (currentWindow != nullptr) {
        currentWindow->update(encoderPress, encoderMove, &currentWindow);
        if (backPress) currentWindow = currentWindow->previous;

    } else if (backPress || encoderPress) {
        currentWindow = startWindow;
    }

    // probably isnt needed
    encoderPress = false;
    backPress = false;
    encoderMove = 0;

    rgbLed.Set(ledRed.value, ledGreen.value, ledBlue.value);

    controlUpdateReady = false;
    
}


void draw(void) {

    display.Fill(false);

    if (currentWindow != nullptr) {
        currentWindow->draw(&display);
    } else { // todo: remove, for testing
        char time_str[12];

        PitchShifter* sh = static_cast<PitchShifter*>(effects[1]);

        display.SetCursor(2, 2); //
        sprintf(time_str, "f %d", sh->fft_time);
        display.WriteString(time_str, Font_7x10, true);
        
        display.SetCursor(2, 14);
        sprintf(time_str, "p %d", sh->process_time);
        display.WriteString(time_str, Font_7x10, true);

        display.SetCursor(2, 26);
        sprintf(time_str, "i %d", sh->ifft_time);
        display.WriteString(time_str, Font_7x10, true);

        display.SetCursor(2, 38);
        sprintf(time_str, "r %d", sh->resample_time);
        display.WriteString(time_str, Font_7x10, true);

        display.SetCursor(2, 50); // comes out to 666us, should be perfect
        sprintf(time_str, "c %d", cb_time);
        display.WriteString(time_str, Font_7x10, true);

        display.SetCursor(60, 50); // comes out to 666us, should be perfect
        snprintf(time_str, 12, "cm %d", cb_max_time);
        display.WriteString(time_str, Font_7x10, true);
        
        // DO MATH TO CHECK IF SHIFTER TIMER IS BLOCKING AUDIO CB this is not the case broleo
        // if audio cb runs in less than 700us then probably thats whats wrong or something


    }

    display.Update();

}
