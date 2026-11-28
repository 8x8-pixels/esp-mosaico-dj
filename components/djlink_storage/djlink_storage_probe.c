#include "djlink_storage_probe.h"
#include "djlink_storage_commit.h"
#include "djlink_rekordbox_catalog.h"

#include <dirent.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#if CONFIG_NAND_FLASH_ENABLE_BDL
#include "esp_blockdev.h"
#include "esp_nand_blockdev.h"
#include "spi_nand_flash.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "freertos/task.h"
#endif

static const char *tag = "djlink_storage";

typedef enum {
    storage_mode_probe,
    storage_mode_msc,
    storage_mode_keep_mounted,
} storage_mode_t;

enum {
    nand_gpio_clk = 20,
    nand_gpio_d = 21,
    nand_gpio_q = 22,
    nand_gpio_cs = 23,
    nand_gpio_hold = 24,
    nand_gpio_wp = 25,
    nand_probe_clock_hz = 20 * 1000 * 1000,
    filesystem_path_capacity = 256,
};

static char first_wave_path[filesystem_path_capacity];
static char first_mp3_path[filesystem_path_capacity];
static char mp3_paths[32][filesystem_path_capacity];
static size_t mp3_count;
static djlink_rekordbox_catalog_t rekordbox_catalog;

static esp_err_t configure_control_pin(gpio_num_t pin)
{
    const gpio_config_t config = {
        .pin_bit_mask = BIT64(pin),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_set_level(pin, 1), tag, "preload GPIO%d failed", pin);
    ESP_RETURN_ON_ERROR(gpio_config(&config), tag, "configure GPIO%d failed", pin);
    return gpio_set_level(pin, 1);
}

static esp_err_t read_feature(spi_device_handle_t device, uint8_t address, uint8_t *value)
{
    spi_transaction_ext_t transaction = {
        .base = {
            .flags = SPI_TRANS_VARIABLE_ADDR | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_USE_RXDATA,
            .rxlength = 8,
            .addr = address,
            .cmd = 0x0f,
        },
        .address_bits = 8,
        .command_bits = 8,
    };
    ESP_RETURN_ON_ERROR(spi_device_transmit(device, (spi_transaction_t *)&transaction), tag,
                        "GET FEATURE 0x%02x failed", address);
    *value = transaction.base.rx_data[0];
    return ESP_OK;
}

static esp_err_t read_id(spi_device_handle_t device, uint8_t id[2])
{
    spi_transaction_ext_t transaction = {
        .base = {
            .flags = SPI_TRANS_VARIABLE_ADDR | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_USE_RXDATA,
            .rxlength = 16,
            .addr = 0,
            .cmd = 0x9f,
        },
        .address_bits = 8,
        .command_bits = 8,
    };
    ESP_RETURN_ON_ERROR(spi_device_transmit(device, (spi_transaction_t *)&transaction), tag,
                        "READ ID failed");
    id[0] = transaction.base.rx_data[0];
    id[1] = transaction.base.rx_data[1];
    return ESP_OK;
}

static esp_err_t read_driver_device_id(spi_device_handle_t device, uint8_t *device_id)
{
    spi_transaction_ext_t transaction = {
        .base = {
            .flags = SPI_TRANS_VARIABLE_ADDR | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_USE_RXDATA,
            .rxlength = 8,
            .addr = 0,
            .cmd = 0x9f,
        },
        .address_bits = 16,
        .command_bits = 8,
    };
    ESP_RETURN_ON_ERROR(spi_device_transmit(device, (spi_transaction_t *)&transaction), tag,
                        "driver-style READ ID failed");
    *device_id = transaction.base.rx_data[0];
    return ESP_OK;
}

static esp_err_t write_feature(spi_device_handle_t device, uint8_t address, uint8_t value)
{
    spi_transaction_ext_t transaction = {
        .base = {
            .flags = SPI_TRANS_VARIABLE_ADDR | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_USE_TXDATA,
            .length = 8,
            .addr = address,
            .cmd = 0x1f,
        },
        .address_bits = 8,
        .command_bits = 8,
    };
    transaction.base.tx_data[0] = value;
    return spi_device_transmit(device, (spi_transaction_t *)&transaction);
}

#if CONFIG_NAND_FLASH_ENABLE_BDL
typedef struct {
    uint32_t entries;
    uint32_t directories;
    uint32_t regular_files;
    uint32_t readable_files;
    uint32_t riff_wave_files;
    size_t sample_bytes;
} filesystem_contents_t;

// Scans path in place (one shared buffer) to keep main-task stack use flat across depths.
static esp_err_t scan_directory(char *path, size_t path_length, uint32_t depth,
                                filesystem_contents_t *contents)
{
    DIR *directory = opendir(path);
    if (!directory) return ESP_FAIL;

    struct dirent *entry = NULL;
    while ((entry = readdir(directory)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        contents->entries++;

        int appended = snprintf(path + path_length, filesystem_path_capacity - path_length, "/%s",
                                entry->d_name);
        if (appended < 0 || path_length + (size_t)appended >= filesystem_path_capacity) {
            path[path_length] = '\0';
            ESP_LOGW(tag, "filesystem_entry,v1,depth=%" PRIu32 ",type=skipped,reason=path_too_long",
                     depth);
            continue;
        }

        struct stat file_stat = {0};
        if (stat(path, &file_stat) != 0) {
            ESP_LOGW(tag, "filesystem_entry,v1,depth=%" PRIu32 ",type=unknown,path=%s", depth, path);
        } else if (S_ISDIR(file_stat.st_mode)) {
            contents->directories++;
            ESP_LOGI(tag, "filesystem_entry,v1,depth=%" PRIu32 ",type=dir,path=%s", depth, path);
            if (depth == 0 &&
                scan_directory(path, path_length + (size_t)appended, depth + 1, contents) != ESP_OK) {
                ESP_LOGW(tag, "filesystem_entry,v1,depth=1,type=open_failed,path=%s", path);
            }
        } else if (S_ISREG(file_stat.st_mode)) {
            contents->regular_files++;
            uint8_t sample[32];
            size_t sample_length = 0;
            FILE *file = fopen(path, "rb");
            bool readable = file != NULL;
            if (readable) {
                sample_length = fread(sample, 1, sizeof(sample), file);
                fclose(file);
                contents->readable_files++;
                contents->sample_bytes += sample_length;
            }
            bool riff_wave = sample_length >= 12 && memcmp(sample, "RIFF", 4) == 0 &&
                             memcmp(sample + 8, "WAVE", 4) == 0;
            if (riff_wave && contents->riff_wave_files++ == 0) {
                strlcpy(first_wave_path, path, sizeof(first_wave_path));
            }
            const char *extension = strrchr(entry->d_name, '.');
            if (readable && extension && strcasecmp(extension, ".mp3") == 0 && !first_mp3_path[0]) {
                strlcpy(first_mp3_path, path, sizeof(first_mp3_path));
            }
            if (readable && extension && strcasecmp(extension, ".mp3") == 0) {
                if (mp3_count < 32) strlcpy(mp3_paths[mp3_count++], path, filesystem_path_capacity);
                else ESP_LOGW(tag, "MP3 list capacity reached: %s", path);
            }
            ESP_LOGI(tag,
                     "filesystem_entry,v1,depth=%" PRIu32 ",type=file,size=%ld,readable=%d,"
                     "riff_wave=%d,path=%s",
                     depth, (long)file_stat.st_size, readable, riff_wave, path);
        }
        path[path_length] = '\0';
    }
    return closedir(directory) == 0 ? ESP_OK : ESP_FAIL;
}

static esp_err_t probe_filesystem_contents(void)
{
    char path[filesystem_path_capacity] = "/dj";
    filesystem_contents_t contents = {0};
    first_wave_path[0] = '\0';
    first_mp3_path[0] = '\0';
    mp3_count = 0;
    esp_err_t result = scan_directory(path, strlen(path), 0, &contents);
    if (result != ESP_OK) return result;

    ESP_LOGI(tag,
             "filesystem_contents,v2,depth_limit=1,entries=%" PRIu32 ",directories=%" PRIu32
             ",regular_files=%" PRIu32 ",readable_files=%" PRIu32 ",riff_wave_files=%" PRIu32
             ",sample_bytes=%u",
             contents.entries, contents.directories, contents.regular_files,
             contents.readable_files, contents.riff_wave_files, (unsigned)contents.sample_bytes);
    return ESP_OK;
}
#endif

#if CONFIG_NAND_FLASH_ENABLE_BDL
static void storage_msc_event(tinyusb_msc_storage_handle_t handle,
                              tinyusb_msc_event_t *event, void *arg)
{
    (void)handle;
    (void)arg;
    ESP_LOGI(tag, "msc_event,v1,event=%d,owner=%s", event->id,
             event->mount_point == TINYUSB_MSC_STORAGE_MOUNT_APP ? "app" : "usb");
}

typedef struct {
    tinyusb_msc_storage_handle_t storage;
    esp_blockdev_handle_t blockdev;
    bool usb_installed, msc_installed, write_enabled;
} msc_commit_context_t;

static esp_blockdev_handle_t held_bdl, held_raw_bdl; // raw is borrowed; WL owns its lifetime
static bool held_fat_mounted;
static msc_commit_context_t msc_context;
static djlink_storage_commit_phase_t msc_phase;

static int storage_commit_step(void *argument, djlink_storage_commit_phase_t phase)
{
    msc_commit_context_t *context = argument;
    static const char *names[] = {"unmap_drain", "usb_stop", "msc_stop", "sync", "mount_ro", "inspect"};
    esp_err_t result = ESP_ERR_INVALID_STATE;
    switch (phase) {
    case DJLINK_STORAGE_UNMAP:
        if (!context->storage) return ESP_OK;
        result = tinyusb_msc_delete_storage(context->storage);
        if (result == ESP_OK) context->storage = NULL;
        break;
    case DJLINK_STORAGE_USB_STOP:
        if (!context->usb_installed) return ESP_OK;
        result = tinyusb_driver_uninstall();
        if (result == ESP_OK) context->usb_installed = false;
        break;
    case DJLINK_STORAGE_MSC_STOP:
        if (!context->msc_installed) return ESP_OK;
        result = tinyusb_msc_uninstall_driver();
        if (result == ESP_OK) context->msc_installed = false;
        break;
    case DJLINK_STORAGE_SYNC:
        result = context->blockdev->ops->sync ? context->blockdev->ops->sync(context->blockdev) : ESP_ERR_NOT_SUPPORTED;
        break;
    case DJLINK_STORAGE_MOUNT: {
        context->blockdev->device_flags.read_only = true;
        held_raw_bdl->device_flags.read_only = true;
        const esp_vfs_fat_mount_config_t config = {.max_files = 4, .read_only = true, .format_if_mount_failed = false};
        result = esp_vfs_fat_bdl_mount("/dj", context->blockdev, &config);
        if (result == ESP_OK) { held_fat_mounted = true; context->write_enabled = false; }
        break;
    }
    case DJLINK_STORAGE_INSPECT:
        result = probe_filesystem_contents();
        break;
    default: return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGW(tag, "msc_commit,v1,phase=%s,result=%s", names[phase], esp_err_to_name(result));
    return result;
}

static esp_err_t open_msc(void)
{
    if (!held_bdl || msc_context.write_enabled) return ESP_ERR_INVALID_STATE;
    if (!djlink_storage_library_invalidate()) return ESP_FAIL;
    if (held_fat_mounted) {
        esp_err_t result = esp_vfs_fat_bdl_unmount("/dj", held_bdl);
        if (result != ESP_OK) return result;
        held_fat_mounted = false;
    }
    held_raw_bdl->device_flags.read_only = false;
    held_bdl->device_flags.read_only = false;
    msc_context = (msc_commit_context_t){.blockdev = held_bdl, .write_enabled = true};
    msc_phase = DJLINK_STORAGE_UNMAP;
    const tinyusb_msc_driver_config_t driver_config = {
        .user_flags.auto_mount_off = 1,
        .callback = storage_msc_event,
    };
    ESP_RETURN_ON_ERROR(tinyusb_msc_install_driver(&driver_config), tag,
                        "install MSC driver failed");
    msc_context.msc_installed = true;
    const tinyusb_msc_storage_config_t storage_config = {
        .medium.blockdev = held_bdl,
        .fat_fs = {
            .base_path = "/dj",
            .config = {
                .max_files = 4,
                .read_only = true,
                .format_if_mount_failed = false,
            },
            .do_not_format = true,
        },
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB,
    };
    esp_err_t result = tinyusb_msc_new_storage_blockdev(&storage_config, &msc_context.storage);
    if (result != ESP_OK) return result;
    const tinyusb_config_t usb_config = TINYUSB_CONFIG_HIGH_SPEED(NULL, NULL);
    result = tinyusb_driver_install(&usb_config);
    if (result != ESP_OK) return result;
    msc_context.usb_installed = true;
    ESP_LOGI(tag, "msc_ready,v1,owner=usb,format=disabled,dj=stopped");
    ESP_LOGW(tag, "After safe removal on the PC, use COMMIT & RETURN TO DECK (or UART d/D)");
    return ESP_OK;
}
#endif

static esp_err_t storage_run(storage_mode_t mode)
{
    spi_device_handle_t device = NULL;
    bool bus_initialized = false;
    bool feature_restore_required = false;
    esp_err_t ret = ESP_OK;
#if CONFIG_NAND_FLASH_ENABLE_BDL
    const bool msc_mode = mode == storage_mode_msc;
    esp_blockdev_handle_t flash_bdl = NULL;
    esp_blockdev_handle_t wl_bdl = NULL;
    esp_blockdev_handle_t raw_borrow = NULL;
    bool fat_mounted = false;
#endif

    ESP_LOGW(tag, "driver probe: ID/geometry/bad-block markers and guarded filesystem probe");
    ESP_GOTO_ON_ERROR(configure_control_pin((gpio_num_t)nand_gpio_hold), cleanup, tag,
                      "release HOLD failed");
    ESP_GOTO_ON_ERROR(configure_control_pin((gpio_num_t)nand_gpio_wp), cleanup, tag,
                      "release WP failed");
    const spi_bus_config_t bus_config = {
        .mosi_io_num = nand_gpio_d,
        .miso_io_num = nand_gpio_q,
        .sclk_io_num = nand_gpio_clk,
        .quadhd_io_num = GPIO_NUM_NC,
        .quadwp_io_num = GPIO_NUM_NC,
        .max_transfer_sz = 4096,
    };
    ESP_GOTO_ON_ERROR(spi_bus_initialize(SPI3_HOST, &bus_config, SPI_DMA_CH_AUTO), cleanup, tag,
                      "initialize SPI3 failed");
    bus_initialized = true;

    const spi_device_interface_config_t device_config = {
        .clock_speed_hz = nand_probe_clock_hz,
        .mode = 0,
        .spics_io_num = nand_gpio_cs,
        .queue_size = 1,
        .flags = SPI_DEVICE_HALFDUPLEX,
    };
    ESP_GOTO_ON_ERROR(spi_bus_add_device(SPI3_HOST, &device_config, &device), cleanup, tag,
                      "add NAND device failed");

    uint8_t id[2] = {0};
    uint8_t protection = 0;
    uint8_t configuration = 0;
    uint8_t status = 0;
    uint8_t driver_device_id = 0;
    ESP_GOTO_ON_ERROR(read_id(device, id), cleanup, tag, "read NAND ID failed");
    ESP_GOTO_ON_ERROR(read_feature(device, 0xa0, &protection), cleanup, tag,
                      "read protection feature failed");
    ESP_GOTO_ON_ERROR(read_feature(device, 0xb0, &configuration), cleanup, tag,
                      "read configuration feature failed");
    ESP_GOTO_ON_ERROR(read_feature(device, 0xc0, &status), cleanup, tag,
                      "read status feature failed");
    ESP_GOTO_ON_ERROR(read_driver_device_id(device, &driver_device_id), cleanup, tag,
                      "read driver-style NAND device ID failed");

    const bool expected_device = id[0] == 0xc8 && id[1] == 0x91;
    ESP_LOGI(tag,
             "probe,v1,id=%02x:%02x,device=%s,protection=0x%02x,configuration=0x%02x,status=0x%02x",
             id[0], id[1], expected_device ? "gd5f1gm7-family" : "unexpected",
             protection, configuration, status);
    ESP_LOGI(tag, "probe_driver_id,v1,address_bits=16,device=0x%02x", driver_device_id);
    if (!expected_device) {
        ret = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

#if CONFIG_NAND_FLASH_ENABLE_BDL
    feature_restore_required = true;
    spi_nand_flash_config_t nand_config = {
        .device_handle = device,
        .gc_factor = 45,
        .io_mode = SPI_NAND_IO_MODE_SIO,
        .flags = SPI_DEVICE_HALFDUPLEX,
    };
    ESP_GOTO_ON_ERROR(nand_flash_get_blockdev(&nand_config, &flash_bdl), cleanup, tag,
                      "initialize raw NAND BDL failed");

    esp_blockdev_cmd_arg_nand_flash_info_t flash_info = {0};
    uint32_t bad_block_count = 0;
    ESP_GOTO_ON_ERROR(flash_bdl->ops->ioctl(flash_bdl, ESP_BLOCKDEV_CMD_GET_NAND_FLASH_INFO,
                                            &flash_info),
                      cleanup, tag, "read NAND geometry failed");
    ESP_GOTO_ON_ERROR(flash_bdl->ops->ioctl(flash_bdl, ESP_BLOCKDEV_CMD_GET_BAD_BLOCKS_COUNT,
                                            &bad_block_count),
                      cleanup, tag, "scan bad-block markers failed");

    const uint64_t capacity_bytes =
        (uint64_t)flash_info.geometry.num_blocks * flash_info.geometry.block_size;
    ESP_LOGI(tag,
             "geometry,v1,chip=%s,manufacturer=0x%02x,device=0x%04x,page_bytes=%" PRIu32
             ",pages_per_block=%" PRIu32 ",block_bytes=%" PRIu32 ",blocks=%" PRIu32
             ",capacity_bytes=%" PRIu64 ",planes=%" PRIu32 ",bad_blocks=%" PRIu32,
             flash_info.device_info.chip_name, flash_info.device_info.manufacturer_id,
             flash_info.device_info.device_id, flash_info.geometry.page_size,
             UINT32_C(1) << flash_info.geometry.log2_ppb, flash_info.geometry.block_size,
             flash_info.geometry.num_blocks, capacity_bytes, flash_info.geometry.num_planes,
             bad_block_count);
    ESP_LOGI(tag, "health=bad_block_markers_only ecc=unscanned filesystem=unmounted");

#ifdef CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT
    const bool format_mode = true;
#else
    const bool format_mode = false;
#endif
    if ((format_mode || msc_mode) && !djlink_storage_library_invalidate()) { ret=ESP_FAIL; goto cleanup; }
    flash_bdl->device_flags.read_only = !(format_mode || msc_mode);
    ESP_GOTO_ON_ERROR(spi_nand_flash_wl_get_blockdev(flash_bdl, &wl_bdl), cleanup, tag,
                      "initialize NAND WL BDL failed");
    raw_borrow = flash_bdl;
    flash_bdl = NULL;
    wl_bdl->device_flags.read_only = !(format_mode || msc_mode);

    if (msc_mode) {
        held_bdl = wl_bdl; held_raw_bdl = raw_borrow;
        return open_msc(); // retain partial USB resources on failure for finish/retry
    }

    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = format_mode,
        .max_files = 4,
        .allocation_unit_size = 0,
        .disk_status_check_enable = false,
        .use_one_fat = false,
        .read_only = !format_mode,
    };
    if (format_mode) {
        ESP_LOGW(tag, "storage_format,v1,armed=1,scope=entire_nand,filesystem=fatfs");
    }
    esp_err_t mount_result = esp_vfs_fat_bdl_mount("/dj", wl_bdl, &mount_config);
    if (mount_result == ESP_OK) {
        fat_mounted = true;
        ESP_LOGI(tag, "filesystem_probe,v1,result=mounted,path=/dj,read_only=%d,format_on_failure=%d",
                 !format_mode, format_mode);
        ESP_GOTO_ON_ERROR(probe_filesystem_contents(), cleanup, tag,
                          "enumerate mounted filesystem failed");
        if (mode == storage_mode_keep_mounted) {
            // Retain SPI3/BDL for loader-controlled ownership transfer; preserve driver features.
            ESP_LOGI(tag, "filesystem_hold,v1,path=/dj,read_only=1,spi3=owned,first_wave=%s",
                     first_wave_path[0] != '\0' ? first_wave_path : "none");
            held_bdl = wl_bdl; held_raw_bdl = raw_borrow; held_fat_mounted = true;
            return ESP_OK;
        }
    } else if (mount_result == ESP_FAIL) {
        if (mode == storage_mode_keep_mounted) ret = ESP_ERR_NOT_FOUND;
        ESP_LOGW(tag,
                 "filesystem_probe,v1,result=unformatted_or_unrecognized,format=disabled,write_guard=enabled");
    } else {
        ret = mount_result;
        ESP_LOGE(tag, "read-only FAT mount probe failed: %s", esp_err_to_name(mount_result));
        goto cleanup;
    }
#else
    ESP_LOGI(tag, "driver BDL disabled; geometry and bad-block markers not scanned");
#endif

cleanup:
#if CONFIG_NAND_FLASH_ENABLE_BDL
    if (fat_mounted) {
        esp_err_t cleanup_result = esp_vfs_fat_bdl_unmount("/dj", wl_bdl);
        fat_mounted = false;
        if (ret == ESP_OK) ret = cleanup_result;
    }
    if (wl_bdl) {
        esp_err_t cleanup_result = wl_bdl->ops->release(wl_bdl);
        wl_bdl = NULL;
        if (ret == ESP_OK) ret = cleanup_result;
    }
    if (flash_bdl) {
        esp_err_t cleanup_result = flash_bdl->ops->release(flash_bdl);
        flash_bdl = NULL;
        if (ret == ESP_OK) ret = cleanup_result;
    }
#endif
    if (device && feature_restore_required) {
        esp_err_t restore_result = write_feature(device, 0xb0, configuration);
        if (restore_result == ESP_OK) restore_result = write_feature(device, 0xa0, protection);

        uint8_t restored_protection = 0;
        uint8_t restored_configuration = 0;
        if (restore_result == ESP_OK) {
            restore_result = read_feature(device, 0xa0, &restored_protection);
        }
        if (restore_result == ESP_OK) {
            restore_result = read_feature(device, 0xb0, &restored_configuration);
        }
        if (restore_result == ESP_OK &&
            (restored_protection != protection || restored_configuration != configuration)) {
            restore_result = ESP_ERR_INVALID_RESPONSE;
        }
        if (restore_result == ESP_OK) {
            ESP_LOGI(tag, "feature restore verified protection=0x%02x configuration=0x%02x",
                     restored_protection, restored_configuration);
        } else {
            ESP_LOGE(tag, "feature restore failed: %s", esp_err_to_name(restore_result));
        }
        if (ret == ESP_OK) ret = restore_result;
    }
    if (device) {
        esp_err_t cleanup_result = spi_bus_remove_device(device);
        if (ret == ESP_OK) ret = cleanup_result;
    }
    if (bus_initialized) {
        esp_err_t cleanup_result = spi_bus_free(SPI3_HOST);
        if (ret == ESP_OK) ret = cleanup_result;
    }
    gpio_reset_pin((gpio_num_t)nand_gpio_hold);
    gpio_reset_pin((gpio_num_t)nand_gpio_wp);
    if (ret == ESP_OK) {
        ESP_LOGI(tag, "driver probe complete; SPI3 released");
    }
    return ret;
}

esp_err_t djlink_storage_probe_run(void)
{
    return storage_run(storage_mode_probe);
}

esp_err_t djlink_storage_msc_run(void)
{
#if CONFIG_NAND_FLASH_ENABLE_BDL
    if (held_bdl) return open_msc();
#endif
    return storage_run(storage_mode_msc);
}

esp_err_t djlink_storage_msc_finish(void)
{
#if CONFIG_NAND_FLASH_ENABLE_BDL
    if (!held_bdl) return ESP_ERR_INVALID_STATE;
    if (held_fat_mounted && !msc_context.write_enabled) return ESP_OK;
    esp_err_t result = djlink_storage_commit(&msc_phase, storage_commit_step, &msc_context);
    ESP_LOGW(tag, "msc_reclaim,v3,result=%s,phase=%u,local_ready=%d,retry=%d",
        esp_err_to_name(result), (unsigned)msc_phase, result == ESP_OK, result != ESP_OK);
    return result;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t djlink_storage_reload_catalog(void)
{
#if CONFIG_NAND_FLASH_ENABLE_BDL
    if (!held_fat_mounted || msc_context.write_enabled) return ESP_ERR_INVALID_STATE;
    esp_err_t result = probe_filesystem_contents();
    if (result != ESP_OK) return result;
    djlink_rekordbox_catalog_free(&rekordbox_catalog);
    (void)djlink_rekordbox_catalog_load("/dj", &rekordbox_catalog);
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t djlink_storage_mount_for_stream(void)
{
#if CONFIG_NAND_FLASH_ENABLE_BDL
    if (held_bdl) return held_fat_mounted && !msc_context.write_enabled ? ESP_OK : ESP_ERR_INVALID_STATE;
#endif
    esp_err_t result = storage_run(storage_mode_keep_mounted);
    if (result == ESP_OK && !rekordbox_catalog.tracks) {
        bool loaded = djlink_rekordbox_catalog_load("/dj", &rekordbox_catalog);
        ESP_LOGI(tag, "rekordbox_catalog,v1,loaded=%u,source=%u,mp3=%u,skipped=%u,truncated=%u,fallback=%u",
            (unsigned)loaded, (unsigned)rekordbox_catalog.source_count, (unsigned)rekordbox_catalog.count,
            (unsigned)rekordbox_catalog.skipped, (unsigned)rekordbox_catalog.truncated,
            (unsigned)(!loaded || !rekordbox_catalog.count));
        ESP_LOGI(tag, "rekordbox_playlists,v1,nodes=%u,entries=%u,truncated=%u",
            (unsigned)rekordbox_catalog.playlist_count, (unsigned)rekordbox_catalog.playlist_track_count,
            (unsigned)rekordbox_catalog.playlists_truncated);
    }
    return result;
}

const char *djlink_storage_first_wave_path(void)
{
    return first_wave_path[0] != '\0' ? first_wave_path : NULL;
}

const char *djlink_storage_first_mp3_path(void)
{
    if (rekordbox_catalog.count) return rekordbox_catalog.tracks[0].path;
    return first_mp3_path[0] != '\0' ? first_mp3_path : NULL;
}

size_t djlink_storage_mp3_count(void) { return rekordbox_catalog.count ? rekordbox_catalog.count : mp3_count; }
size_t djlink_storage_playlist_count(uint32_t node)
{
    return djlink_rekordbox_playlist_count(&rekordbox_catalog, node);
}

const char *djlink_storage_playlist_name(uint32_t node)
{
    const djlink_rekordbox_playlist_t *item = djlink_rekordbox_playlist(&rekordbox_catalog, node);
    return item ? item->name : "PLAYLIST ROOT";
}

bool djlink_storage_playlist_parent(uint32_t node, uint32_t *parent, bool *is_folder)
{
    const djlink_rekordbox_playlist_t *item = djlink_rekordbox_playlist(&rekordbox_catalog, node);
    if (!item || !parent || !is_folder) return false;
    *parent = item->parent_id; *is_folder = item->is_folder;
    return true;
}

bool djlink_storage_playlist_row(uint32_t node, size_t row, djlink_storage_playlist_row_t *out)
{
    if (!out) return false;
    *out = (djlink_storage_playlist_row_t){0};
    const char *name;
    if (!djlink_rekordbox_playlist_row(&rekordbox_catalog, node, row,
        &out->id, &out->is_track, &out->is_folder, &name)) return false;
    strlcpy(out->name, name, sizeof(out->name));
    return true;
}

const char *djlink_storage_mp3_path(size_t index)
{
    if (rekordbox_catalog.count) return index < rekordbox_catalog.count ? rekordbox_catalog.tracks[index].path : NULL;
    return index < mp3_count ? mp3_paths[index] : NULL;
}

const char *djlink_storage_mp3_title(size_t index)
{
    return index < rekordbox_catalog.count && rekordbox_catalog.tracks[index].title[0] ?
        rekordbox_catalog.tracks[index].title : NULL;
}

unsigned djlink_storage_mp3_bpm_x100(size_t index)
{
    return index < rekordbox_catalog.count ? rekordbox_catalog.tracks[index].bpm_x100 : 0;
}

const char *djlink_storage_mp3_key(size_t index)
{
    return index < rekordbox_catalog.count && rekordbox_catalog.tracks[index].key[0] ?
        rekordbox_catalog.tracks[index].key : NULL;
}

const char *djlink_storage_mp3_analysis_path(const char *audio_path)
{
    if (!audio_path) return NULL;
    for (size_t index = 0; index < rekordbox_catalog.count; index++) {
        const djlink_rekordbox_track_t *track = &rekordbox_catalog.tracks[index];
        if (!strcmp(track->path, audio_path)) return track->anlz_path[0] ? track->anlz_path : NULL;
    }
    return NULL;
}

// Loader has already stopped audio and closed every source before this hook.
bool djlink_storage_library_writable(bool enabled)
{
#if CONFIG_NAND_FLASH_ENABLE_BDL
    if(!held_bdl || !held_raw_bdl || msc_context.write_enabled || msc_context.usb_installed || msc_context.msc_installed) return false;
    if(held_fat_mounted) {
        if(esp_vfs_fat_bdl_unmount("/dj",held_bdl)!=ESP_OK) return false;
        held_fat_mounted=false;
    }
    bool synced=true;
    if(!enabled) synced=held_bdl->ops->sync && held_bdl->ops->sync(held_bdl)==ESP_OK;
    held_bdl->device_flags.read_only=!enabled;held_raw_bdl->device_flags.read_only=!enabled;
    const esp_vfs_fat_mount_config_t config={.max_files=4,.read_only=!enabled,.format_if_mount_failed=false};
    esp_err_t result=esp_vfs_fat_bdl_mount("/dj",held_bdl,&config);
    if(result==ESP_OK) held_fat_mounted=true;
    if(result!=ESP_OK && enabled) {
        held_bdl->device_flags.read_only=true;held_raw_bdl->device_flags.read_only=true;
        const esp_vfs_fat_mount_config_t ro={.max_files=4,.read_only=true,.format_if_mount_failed=false};
        held_fat_mounted=esp_vfs_fat_bdl_mount("/dj",held_bdl,&ro)==ESP_OK;
    }
    return synced && result==ESP_OK;
#else
    (void)enabled;return false;
#endif
}

bool djlink_storage_library_readonly(void)
{
#if CONFIG_NAND_FLASH_ENABLE_BDL
    return held_bdl && held_raw_bdl && held_fat_mounted && !msc_context.write_enabled &&
        !msc_context.usb_installed && !msc_context.msc_installed &&
        held_bdl->device_flags.read_only && held_raw_bdl->device_flags.read_only;
#else
    return false;
#endif
}
