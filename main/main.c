#include "main.h"
#include <stdint.h>
#include <stdlib.h>
#include "minimp3.h"
#include "minimp3_ex.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_spiffs.h"
#include "esp_vfs.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"

static const char *TAG = "MP3_player";

player_status_t player_status = WEITING_FILES;
QueueHandle_t mp3_queue;

static RingbufHandle_t pcm_rb;
static i2s_chan_handle_t tx_chan;

TaskHandle_t mp3_decode_handle = NULL;
TaskHandle_t i2s_play_handle = NULL;
static volatile bool play_pause_status = false;

adc_oneshot_unit_handle_t adc1_handle;
SemaphoreHandle_t sem_volume;
static volatile float volume = VOLUME_MAX / 10; // 10% за замовчуванням
static volatile float prev_volume = VOLUME_MAX / 10; // 10% за замовчуванням
static volatile uint8_t volume_percent = 50;

static i2s_chan_handle_t tx_chan;        // I2S tx channel handler
volatile uint8_t first_decode_flag = 0;
uint32_t current_sample_rate = 0;
volatile int16_t samples = 0;
static int current_hz = 44100;
bool i2s_started = false;

uint8_t audio_index = 0;

// Mount path for the partition
const char *base_path = "/spiflash";
// Handle of the wear levelling library instance
static wl_handle_t wl_handle = WL_INVALID_HANDLE;

const char* files_name [] = {
    "test1.mp3",
    "001.mp3",
    "003.mp3",
    "004.mp3",
    "myfile.txt",
};

void Setup()
{
    //semaphore
    sem_volume = xSemaphoreCreateBinary();
    xSemaphoreGive(sem_volume);
    ESP_LOGI(TAG,"All has bean config");
}

void i2s_init(uint32_t sample_rate)
{
    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 8,
        .dma_frame_num = 1024
    };

    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx_chan, NULL));
    ESP_LOGI(TAG,"after create new channel");

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),

        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = I2S_BCLK,
            .ws   = I2S_WS,
            .dout = I2S_DOUT,
            .din  = I2S_GPIO_UNUSED,
        }
    };

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_chan, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_chan));
}

void mp3FrequencyCheck(int new_fame_hz)
{
    if (new_fame_hz != current_hz) {
        current_hz = new_fame_hz;
        ESP_LOGI(TAG, "Changing sample rate to %lu Hz", current_hz);
        
        i2s_channel_disable(tx_chan);
        
        i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(current_hz);
        i2s_channel_reconfig_std_clock(tx_chan, &clk_cfg);
        
        i2s_channel_enable(tx_chan);
    }
}

void adc_init()
{
    adc_oneshot_unit_init_cfg_t init_config1 = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config1, &adc1_handle));

    adc_oneshot_chan_cfg_t config = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle, VOLUME_ADC_CH, &config));
}

void fs_init(void)
{
    const esp_vfs_fat_mount_config_t mount_config = {
        .max_files = 10,
        .format_if_mount_failed = false,
        .allocation_unit_size = CONFIG_WL_SECTOR_SIZE,//4096
        .use_one_fat = false,
    };

    esp_err_t res = esp_vfs_fat_spiflash_mount_rw_wl(base_path, "storage", &mount_config, &wl_handle);

    if (res != ESP_OK) {
        ESP_LOGE(TAG, "FATFS mount failed: %s", esp_err_to_name(res));
        return;
    }
    ESP_LOGI(TAG, "Filesystem mounted");
    //--------------------------------------

    /*char line[64];
    char *full_path = NULL;
    FILE *f;
    char *pos;
    asprintf(&full_path, "%s/%s", base_path, files_name[2]);
    ESP_LOGI(TAG, "Reading file: %s", full_path);

    struct stat info;
    //struct tm timeinfo;

    if(stat(full_path, &info) < 0){
        ESP_LOGE(TAG, "Failed to read file stats");
        return;
    }

    f = fopen(full_path, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open file for reading");
        return;
    }
    fgets(line, sizeof(line), f);
    fclose(f);
    // strip newline
    pos = strchr(line, '\n');
    if (pos) {
        *pos = '\0';
    }
    ESP_LOGI(TAG, "Read from file: '%s'", line);*/
}

static void volume_task(void *arg)
{
    int adc_raw;
    uint8_t new_percent;

    while (1) {
        adc_oneshot_read(adc1_handle, VOLUME_ADC_CH, &adc_raw);

        new_percent = (adc_raw * 100) / ADC_MAX;

        if (new_percent > 100) { new_percent = 100; }

        // Гістерезис
        if ((new_percent >= volume_percent + VOLUME_HYSTERESIS) ||
            (new_percent <= volume_percent - VOLUME_HYSTERESIS))
        {
            volume_percent = new_percent;
            // 0..100 % → 0..VOLUME_MAX
            if (sem_volume == NULL) {
                ESP_LOGE(TAG, "Semaphore NOT CREATED!");
                vTaskDelete(NULL);
            }
            if(xSemaphoreTake(sem_volume, pdMS_TO_TICKS(100)) == pdTRUE) {
                volume = (volume_percent * VOLUME_MAX) / 100;
                ESP_LOGI(TAG, "volume: %d", volume_percent);
                xSemaphoreGive(sem_volume);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20)); // 50 Гц
    }
}

static void button_task(void *arg)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << BTN_PLAY_PAUSE) |
                        (1ULL << BTN_NEXT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&io_conf);

    while (1)
    {
        if (gpio_get_level(BTN_PLAY_PAUSE) == 0)
        {
            play_pause_status = !play_pause_status;

            if (!play_pause_status) {
                //i2s_channel_disable(tx_chan);
            } else {
                if (tx_chan != NULL) {
                    //i2s_channel_enable(tx_chan);
                }
            }

            vTaskDelay(pdMS_TO_TICKS(100));
        }

        if (gpio_get_level(BTN_NEXT) == 0)
        {
            if (gpio_get_level(BTN_NEXT) == 0) {
                if (audio_index < NUM_OF_TRECK) {
                    audio_index ++;
                } else {
                    audio_index = 0;
                }
            }
            ESP_LOGI(TAG, "audio_index: %d", audio_index);

            vTaskDelay(pdMS_TO_TICKS(100));
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}


static void mp3_decode_task(void *arg)
{
    char path[128];
    uint8_t new_file_flag = 0;
    mp3dec_t mp3d;
    mp3dec_init(&mp3d);

    uint8_t mp3_buf[MP3_BUF_SIZE];
    size_t mp3_data_size = 0;

    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3dec_frame_info_t info;

    while (1)
    {
        snprintf(path, sizeof(path), "%s/%s", base_path, files_name[audio_index]);

        FILE *file = fopen(path, "rb");
        if (!file) {
            ESP_LOGE(TAG,"file open failed");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        ESP_LOGI(TAG, "OPEN FILE: %d", audio_index);
        new_file_flag = 1;
        mp3_data_size = 0;

        while (1)
        {
            size_t bytes_read = fread(mp3_buf + mp3_data_size, 1, MP3_BUF_SIZE - mp3_data_size, file);

            mp3_data_size += bytes_read;

            if (bytes_read == 0 && mp3_data_size == 0)
                break;

            uint8_t *mp3_ptr = mp3_buf;

            while (mp3_data_size > 0)
            {
                int samples = mp3dec_decode_frame(&mp3d, mp3_ptr, mp3_data_size, pcm, &info);
                if (new_file_flag) {
                    new_file_flag = 0;
                    
                    mp3FrequencyCheck(info.hz);
                }
                ESP_LOGI(TAG,"samples=%d channels=%d hz=%d", samples, info.channels, info.hz);


                if (info.frame_bytes == 0)
                    break;

                mp3_ptr += info.frame_bytes;
                mp3_data_size -= info.frame_bytes;

                if (samples > 0)
                {
                    uint32_t pcm_bytes = samples * sizeof(int16_t) * info.channels;
                    uint32_t total_samples = samples * info.channels;
                    //assert(pcm_bytes <= sizeof(pcm));
                    float operating_volume = 0;
                    if(xSemaphoreTake(sem_volume, pdMS_TO_TICKS(100)) == pdTRUE) {
                        operating_volume = volume;
                        xSemaphoreGive(sem_volume);
                        prev_volume = volume;
                    } else {
                        operating_volume = prev_volume;
                    }
                    float tmp = 0;
                    int vol = (int)(operating_volume * 256);

                    for (uint16_t i = 0; i < total_samples; i++) {
                        pcm[i] = (pcm[i] * vol) >> 8;
                    }

                    xRingbufferSend(pcm_rb, pcm, pcm_bytes, portMAX_DELAY);
                }
            }

            if (mp3_data_size > 0) {
                memmove(mp3_buf, mp3_ptr, mp3_data_size);
                //memmove(mp3_buf, mp3_ptr - (MINIMP3_MAX_SAMPLES_PER_FRAME * 2), mp3_data_size + (MINIMP3_MAX_SAMPLES_PER_FRAME * 2));
            }
        }

        fclose(file);

        audio_index++;
        if (audio_index >= NUM_OF_TRECK){
            audio_index = 0;
        }
    }
}

static void i2s_task(void *arg)
{
    size_t item_size;

    while (1)
    {
        uint8_t *pcm = (uint8_t *)xRingbufferReceive(pcm_rb, &item_size, portMAX_DELAY);

        if (pcm)
        {
            size_t written = 0;
            size_t total = 0;

            while (total < item_size)
            {
                i2s_channel_write(tx_chan, pcm + total, item_size - total, &written, pdMS_TO_TICKS(200));
                total += written;
            }

            vRingbufferReturnItem(pcm_rb, pcm);
        }
    }
}

void app_main(void) {
    Setup();
    adc_init();
    fs_init();     
    i2s_init(current_hz);   

    pcm_rb = xRingbufferCreate(131072, RINGBUF_TYPE_BYTEBUF); //128 kbyte

    //xTaskCreate(audio_task,  "audio_task",  65536, NULL, 5, NULL);
    xTaskCreate(volume_task, "volume_task", 4096, NULL, 1, NULL);
    xTaskCreate(mp3_decode_task, "mp3_decode", 65536, NULL, 5, NULL);
    xTaskCreate(i2s_task, "i2s_task", 8192, NULL, 5, NULL);
}
