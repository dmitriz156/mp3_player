#ifndef __MAIN_H
#define __MAIN_H

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_EX_IMPLEMENTATION
#define MINIMP3_NO_STDIO

#include "minimp3.h"
#include "minimp3_ex.h"

#define BTN_PLAY_PAUSE          GPIO_NUM_45
#define BTN_NEXT                GPIO_NUM_46

#define I2S_BCLK                GPIO_NUM_4
#define I2S_WS                  GPIO_NUM_5
#define I2S_DOUT                GPIO_NUM_6
#define I2S_DIN                 GPIO_NUM_7

//#define MP3_BUF_SIZE            (MINIMP3_MAX_SAMPLES_PER_FRAME * 2 * 2)//8192 

#define MP3_BUF_SIZE            32768 // > 32 kbyte
#define PCM_RINGBUF_SIZE        (32 * 1024)

#define VOLUME_STEP_PERCENT     5
#define VOLUME_HYSTERESIS       5

#define VOLUME_ADC_CH           ADC_CHANNEL_0   // GPIO1
#define ADC_MAX                 4095
#define VOLUME_MAX              0.35f           // maximum volume multiplexor value

#define NUM_OF_TRECK            4
#define MP3_CHUNK_SIZE          2048

typedef struct
{
    const uint8_t *start;
    const uint8_t *end; 
} file_ptr_t;

typedef enum
{
    WEITING_FILES,
    READY_TO_PLAY,
    PLAY_INDEX_TRACK,
    PAUSE,
    PLAY_IN_LOOP,
} player_status_t;

#endif /* __MAIN_H */
