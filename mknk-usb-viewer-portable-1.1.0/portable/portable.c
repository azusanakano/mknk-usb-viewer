#define _GNU_SOURCE

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define APP_VERSION "1.1.0-portable"
#define DEFAULT_SYSFS_ROOT "/sys/bus/usb/devices"
#define MAX_DEVICES 256
#define MAX_INTERFACES 16
#define MAX_ENDPOINTS 32
#define MAX_COMMAND_OUTPUT (512U * 1024U)

extern const unsigned char _binary_ui_html_start[];
extern const unsigned char _binary_ui_html_end[];

typedef struct {
    char sys_name[40];
    char address[16];
    char direction[24];
    char transfer_type[32];
    char max_packet_size[32];
    char interval[16];
    char attributes[16];
} UsbEndpoint;

typedef struct {
    char sys_name[80];
    char interface_number[16];
    char alternate_setting[16];
    char class_code[16];
    char class_description[80];
    char subclass_code[16];
    char protocol_code[16];
    char driver[128];
    char modalias[320];
    UsbEndpoint endpoints[MAX_ENDPOINTS];
    int endpoint_count;
} UsbInterface;

typedef struct {
    char sys_name[64];
    char sysfs_path[PATH_MAX];
    char parent_key[64];
    char bus_number[16];
    char device_number[16];
    char device_path[64];
    char port_chain[160];
    char vendor_id[16];
    char product_id[16];
    char manufacturer[256];
    char product[256];
    char serial[256];
    char usb_version[32];
    char device_version[32];
    char speed[32];
    char speed_description[96];
    char device_class[16];
    char class_description[80];
    char device_subclass[16];
    char device_protocol[16];
    char max_packet_size_0[32];
    char configuration_count[16];
    char active_configuration[16];
    char max_children[16];
    char max_power[32];
    int max_power_ma;
    char power_mode[32];
    bool remote_wakeup;
    char authorized[16];
    char removable[32];
    char driver[512];
    bool is_root_hub;
    UsbInterface interfaces[MAX_INTERFACES];
    int interface_count;
} UsbDevice;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StringBuffer;

static char g_sysfs_root[PATH_MAX] = DEFAULT_SYSFS_ROOT;
static volatile sig_atomic_t g_running = 1;

static void copy_text(char *destination, size_t size, const char *source) {
    if (size == 0) return;
    if (!source) source = "";
    size_t length = strnlen(source, size - 1);
    memmove(destination, source, length);
    destination[length] = '\0';
}

static void path_join(char *output, size_t size, const char *left, const char *right) {
    if (size == 0) return;
    size_t left_length = strnlen(left, size - 1);
    memmove(output, left, left_length);
    size_t used = left_length;
    if (used < size - 1 && (used == 0 || output[used - 1] != '/')) output[used++] = '/';
    size_t right_length = strnlen(right, size - used - 1);
    memmove(output + used, right, right_length);
    output[used + right_length] = '\0';
}

static void trim_text(char *text) {
    size_t length = strlen(text);
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r' || text[length - 1] == ' ' || text[length - 1] == '\t' || text[length - 1] == '\0')) {
        text[--length] = '\0';
    }
    size_t start = 0;
    while (text[start] == ' ' || text[start] == '\t' || text[start] == '\r' || text[start] == '\n') start++;
    if (start > 0) memmove(text, text + start, strlen(text + start) + 1);
}

static bool read_attribute(const char *directory, const char *name, char *output, size_t size) {
    char path[PATH_MAX];
    path_join(path, sizeof(path), directory, name);
    int descriptor = open(path, O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) {
        if (size) output[0] = '\0';
        return false;
    }
    ssize_t count = read(descriptor, output, size > 0 ? size - 1 : 0);
    close(descriptor);
    if (count < 0 || size == 0) {
        if (size) output[0] = '\0';
        return false;
    }
    output[count] = '\0';
    for (ssize_t index = 0; index < count; index++) {
        if (output[index] == '\0') output[index] = ' ';
    }
    trim_text(output);
    return true;
}

static bool attribute_exists(const char *directory, const char *name) {
    char path[PATH_MAX];
    path_join(path, sizeof(path), directory, name);
    return access(path, R_OK) == 0;
}

static void read_driver(const char *directory, char *output, size_t size) {
    char path[PATH_MAX];
    char target[PATH_MAX];
    path_join(path, sizeof(path), directory, "driver");
    ssize_t length = readlink(path, target, sizeof(target) - 1);
    if (length < 0) {
        if (size) output[0] = '\0';
        return;
    }
    target[length] = '\0';
    const char *base = strrchr(target, '/');
    copy_text(output, size, base ? base + 1 : target);
}

static long parse_hex(const char *value) {
    if (!value || !*value) return 0;
    return strtol(value, NULL, 16);
}

static int parse_power_ma(const char *value) {
    if (!value) return 0;
    return atoi(value);
}

static const char *usb_class_name(const char *code) {
    switch ((int)parse_hex(code)) {
        case 0x00: return "インターフェースごとに定義";
        case 0x01: return "オーディオ";
        case 0x02: return "通信 (CDC)";
        case 0x03: return "HID (キーボード・マウス等)";
        case 0x05: return "物理インターフェース";
        case 0x06: return "画像";
        case 0x07: return "プリンター";
        case 0x08: return "マスストレージ";
        case 0x09: return "USBハブ";
        case 0x0a: return "CDCデータ";
        case 0x0b: return "スマートカード";
        case 0x0d: return "コンテンツセキュリティ";
        case 0x0e: return "ビデオ";
        case 0x0f: return "パーソナルヘルスケア";
        case 0x10: return "オーディオ／ビデオ";
        case 0x11: return "Billboard";
        case 0x12: return "USB Type-Cブリッジ";
        case 0x3c: return "I3Cデバイス";
        case 0xdc: return "診断デバイス";
        case 0xe0: return "ワイヤレスコントローラー";
        case 0xef: return "その他";
        case 0xfe: return "アプリケーション固有";
        case 0xff: return "ベンダー固有";
        default: return "未登録クラス";
    }
}

static void make_speed_description(const char *speed, char *output, size_t size) {
    if (!speed || !*speed) { copy_text(output, size, "不明"); return; }
    double value = strtod(speed, NULL);
    if (value == 1.5) copy_text(output, size, "Low-Speed (1.5 Mb/s)");
    else if (value == 12.0) copy_text(output, size, "Full-Speed (12 Mb/s)");
    else if (value == 480.0) copy_text(output, size, "High-Speed (480 Mb/s)");
    else if (value == 5000.0) copy_text(output, size, "SuperSpeed (5 Gb/s)");
    else if (value == 10000.0) copy_text(output, size, "SuperSpeed+ (10 Gb/s)");
    else if (value == 20000.0) copy_text(output, size, "USB 3.2 (20 Gb/s)");
    else if (value == 40000.0) copy_text(output, size, "USB4 (40 Gb/s)");
    else if (value == 80000.0) copy_text(output, size, "USB4 (80 Gb/s)");
    else if (value >= 1000.0) snprintf(output, size, "%.3g Gb/s", value / 1000.0);
    else snprintf(output, size, "%.4g Mb/s", value);
}

static void make_parent_key(const char *name, char *output, size_t size) {
    output[0] = '\0';
    if (strncmp(name, "usb", 3) == 0) return;
    const char *dash = strchr(name, '-');
    if (!dash) return;
    const char *last_dot = strrchr(dash + 1, '.');
    if (last_dot) {
        size_t length = (size_t)(last_dot - name);
        if (length >= size) length = size - 1;
        memcpy(output, name, length);
        output[length] = '\0';
    } else {
        size_t bus_length = (size_t)(dash - name);
        snprintf(output, size, "usb%.*s", (int)bus_length, name);
    }
}

static void make_port_chain(const char *name, char *output, size_t size) {
    if (strncmp(name, "usb", 3) == 0) { copy_text(output, size, "ルートハブ"); return; }
    const char *ports = strchr(name, '-');
    if (!ports) { copy_text(output, size, "不明"); return; }
    ports++;
    output[0] = '\0';
    while (*ports && strlen(output) + 8 < size) {
        if (*ports == '.') strncat(output, " → ", size - strlen(output) - 1);
        else {
            char character[2] = {*ports, '\0'};
            strncat(output, character, size - strlen(output) - 1);
        }
        ports++;
    }
}

static void append_unique_driver(char *drivers, size_t size, const char *driver) {
    if (!driver || !*driver) return;
    const char *position = drivers;
    size_t driver_length = strlen(driver);
    while (*position) {
        while (*position == ' ' || *position == ',') position++;
        const char *end = strchr(position, ',');
        size_t length = end ? (size_t)(end - position) : strlen(position);
        while (length > 0 && position[length - 1] == ' ') length--;
        if (length == driver_length && strncmp(position, driver, length) == 0) return;
        if (!end) break;
        position = end + 1;
    }
    size_t used = strnlen(drivers, size);
    if (used >= size) return;
    if (used > 0) {
        copy_text(drivers + used, size - used, ", ");
        used = strnlen(drivers, size);
    }
    if (used < size) copy_text(drivers + used, size - used, driver);
}

static const char *endpoint_type(long attributes) {
    switch (attributes & 3) {
        case 0: return "制御";
        case 1: return "アイソクロナス";
        case 2: return "バルク";
        case 3: return "割り込み";
        default: return "不明";
    }
}

static void read_endpoints(const char *interface_path, UsbInterface *interface) {
    DIR *directory = opendir(interface_path);
    if (!directory) return;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL && interface->endpoint_count < MAX_ENDPOINTS) {
        if (strncmp(entry->d_name, "ep_", 3) != 0) continue;
        char endpoint_path[PATH_MAX];
        path_join(endpoint_path, sizeof(endpoint_path), interface_path, entry->d_name);
        UsbEndpoint *endpoint = &interface->endpoints[interface->endpoint_count];
        memset(endpoint, 0, sizeof(*endpoint));
        copy_text(endpoint->sys_name, sizeof(endpoint->sys_name), entry->d_name);
        read_attribute(endpoint_path, "bEndpointAddress", endpoint->address, sizeof(endpoint->address));
        read_attribute(endpoint_path, "bmAttributes", endpoint->attributes, sizeof(endpoint->attributes));
        read_attribute(endpoint_path, "wMaxPacketSize", endpoint->max_packet_size, sizeof(endpoint->max_packet_size));
        read_attribute(endpoint_path, "bInterval", endpoint->interval, sizeof(endpoint->interval));
        copy_text(endpoint->direction, sizeof(endpoint->direction), (parse_hex(endpoint->address) & 0x80) ? "入力 (IN)" : "出力 (OUT)");
        copy_text(endpoint->transfer_type, sizeof(endpoint->transfer_type), endpoint_type(parse_hex(endpoint->attributes)));
        interface->endpoint_count++;
    }
    closedir(directory);
}

static void read_interfaces(UsbDevice *device) {
    DIR *directory = opendir(g_sysfs_root);
    if (!directory) return;
    char prefix[80];
    if (device->is_root_hub) snprintf(prefix, sizeof(prefix), "%s-0", device->sys_name + 3);
    else copy_text(prefix, sizeof(prefix), device->sys_name);
    size_t prefix_length = strlen(prefix);
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL && device->interface_count < MAX_INTERFACES) {
        if (strncmp(entry->d_name, prefix, prefix_length) != 0 || entry->d_name[prefix_length] != ':') continue;
        char interface_path[PATH_MAX];
        path_join(interface_path, sizeof(interface_path), g_sysfs_root, entry->d_name);
        UsbInterface *interface = &device->interfaces[device->interface_count];
        memset(interface, 0, sizeof(*interface));
        if (!read_attribute(interface_path, "bInterfaceClass", interface->class_code, sizeof(interface->class_code))) continue;
        copy_text(interface->sys_name, sizeof(interface->sys_name), entry->d_name);
        read_attribute(interface_path, "bInterfaceNumber", interface->interface_number, sizeof(interface->interface_number));
        read_attribute(interface_path, "bAlternateSetting", interface->alternate_setting, sizeof(interface->alternate_setting));
        read_attribute(interface_path, "bInterfaceSubClass", interface->subclass_code, sizeof(interface->subclass_code));
        read_attribute(interface_path, "bInterfaceProtocol", interface->protocol_code, sizeof(interface->protocol_code));
        read_attribute(interface_path, "modalias", interface->modalias, sizeof(interface->modalias));
        copy_text(interface->class_description, sizeof(interface->class_description), usb_class_name(interface->class_code));
        read_driver(interface_path, interface->driver, sizeof(interface->driver));
        append_unique_driver(device->driver, sizeof(device->driver), interface->driver);
        read_endpoints(interface_path, interface);
        device->interface_count++;
    }
    closedir(directory);
}

static bool has_device(const UsbDevice *devices, int count, const char *key) {
    for (int index = 0; index < count; index++) if (strcmp(devices[index].sys_name, key) == 0) return true;
    return false;
}

static int compare_devices(const void *left, const void *right) {
    const UsbDevice *a = (const UsbDevice *)left;
    const UsbDevice *b = (const UsbDevice *)right;
    return strverscmp(a->sys_name, b->sys_name);
}

static int scan_devices(UsbDevice *devices, int maximum, char *error, size_t error_size) {
    DIR *directory = opendir(g_sysfs_root);
    if (!directory) {
        snprintf(error, error_size, "USB sysfsを開けません: %.380s (%s)", g_sysfs_root, strerror(errno));
        return -1;
    }
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL && count < maximum) {
        if (entry->d_name[0] == '.' || strchr(entry->d_name, ':')) continue;
        char device_path[PATH_MAX];
        path_join(device_path, sizeof(device_path), g_sysfs_root, entry->d_name);
        if (!attribute_exists(device_path, "idVendor") || !attribute_exists(device_path, "idProduct")) continue;
        UsbDevice *device = &devices[count];
        memset(device, 0, sizeof(*device));
        copy_text(device->sys_name, sizeof(device->sys_name), entry->d_name);
        char resolved[PATH_MAX];
        if (realpath(device_path, resolved)) copy_text(device->sysfs_path, sizeof(device->sysfs_path), resolved);
        else copy_text(device->sysfs_path, sizeof(device->sysfs_path), device_path);
        device->is_root_hub = strncmp(entry->d_name, "usb", 3) == 0;
        make_parent_key(entry->d_name, device->parent_key, sizeof(device->parent_key));
        make_port_chain(entry->d_name, device->port_chain, sizeof(device->port_chain));
        read_attribute(device_path, "busnum", device->bus_number, sizeof(device->bus_number));
        read_attribute(device_path, "devnum", device->device_number, sizeof(device->device_number));
        read_attribute(device_path, "devpath", device->device_path, sizeof(device->device_path));
        read_attribute(device_path, "idVendor", device->vendor_id, sizeof(device->vendor_id));
        read_attribute(device_path, "idProduct", device->product_id, sizeof(device->product_id));
        read_attribute(device_path, "manufacturer", device->manufacturer, sizeof(device->manufacturer));
        read_attribute(device_path, "product", device->product, sizeof(device->product));
        read_attribute(device_path, "serial", device->serial, sizeof(device->serial));
        read_attribute(device_path, "version", device->usb_version, sizeof(device->usb_version));
        read_attribute(device_path, "bcdDevice", device->device_version, sizeof(device->device_version));
        read_attribute(device_path, "speed", device->speed, sizeof(device->speed));
        make_speed_description(device->speed, device->speed_description, sizeof(device->speed_description));
        read_attribute(device_path, "bDeviceClass", device->device_class, sizeof(device->device_class));
        copy_text(device->class_description, sizeof(device->class_description), usb_class_name(device->device_class));
        read_attribute(device_path, "bDeviceSubClass", device->device_subclass, sizeof(device->device_subclass));
        read_attribute(device_path, "bDeviceProtocol", device->device_protocol, sizeof(device->device_protocol));
        read_attribute(device_path, "bMaxPacketSize0", device->max_packet_size_0, sizeof(device->max_packet_size_0));
        read_attribute(device_path, "bNumConfigurations", device->configuration_count, sizeof(device->configuration_count));
        read_attribute(device_path, "bConfigurationValue", device->active_configuration, sizeof(device->active_configuration));
        read_attribute(device_path, "maxchild", device->max_children, sizeof(device->max_children));
        read_attribute(device_path, "bMaxPower", device->max_power, sizeof(device->max_power));
        device->max_power_ma = parse_power_ma(device->max_power);
        char attributes[32] = "";
        read_attribute(device_path, "bmAttributes", attributes, sizeof(attributes));
        long attribute_value = parse_hex(attributes);
        copy_text(device->power_mode, sizeof(device->power_mode), (attribute_value & 0x40) ? "セルフパワー" : "バスパワー");
        device->remote_wakeup = (attribute_value & 0x20) != 0;
        read_attribute(device_path, "authorized", device->authorized, sizeof(device->authorized));
        read_attribute(device_path, "removable", device->removable, sizeof(device->removable));
        read_interfaces(device);
        count++;
    }
    closedir(directory);
    qsort(devices, (size_t)count, sizeof(*devices), compare_devices);
    for (int index = 0; index < count; index++) {
        if (*devices[index].parent_key && !has_device(devices, count, devices[index].parent_key)) devices[index].parent_key[0] = '\0';
    }
    if (count == maximum) snprintf(error, error_size, "表示上限の%d台に達しました。", maximum);
    else if (error_size) error[0] = '\0';
    return count;
}

static void buffer_init(StringBuffer *buffer) {
    buffer->cap = 4096;
    buffer->len = 0;
    buffer->data = malloc(buffer->cap);
    if (!buffer->data) { perror("malloc"); exit(1); }
    buffer->data[0] = '\0';
}

static void buffer_reserve(StringBuffer *buffer, size_t extra) {
    if (buffer->len + extra + 1 <= buffer->cap) return;
    size_t capacity = buffer->cap;
    while (capacity < buffer->len + extra + 1) capacity *= 2;
    char *data = realloc(buffer->data, capacity);
    if (!data) { perror("realloc"); exit(1); }
    buffer->data = data;
    buffer->cap = capacity;
}

static void buffer_append_n(StringBuffer *buffer, const char *text, size_t length) {
    buffer_reserve(buffer, length);
    memcpy(buffer->data + buffer->len, text, length);
    buffer->len += length;
    buffer->data[buffer->len] = '\0';
}

static void buffer_append(StringBuffer *buffer, const char *text) {
    buffer_append_n(buffer, text, strlen(text));
}

static void buffer_printf(StringBuffer *buffer, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    va_list copy;
    va_copy(copy, arguments);
    int needed = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (needed < 0) { va_end(arguments); return; }
    buffer_reserve(buffer, (size_t)needed);
    vsnprintf(buffer->data + buffer->len, buffer->cap - buffer->len, format, arguments);
    buffer->len += (size_t)needed;
    va_end(arguments);
}

static void json_string(StringBuffer *buffer, const char *text) {
    buffer_append(buffer, "\"");
    const unsigned char *position = (const unsigned char *)(text ? text : "");
    while (*position) {
        unsigned char character = *position++;
        switch (character) {
            case '\"': buffer_append(buffer, "\\\""); break;
            case '\\': buffer_append(buffer, "\\\\"); break;
            case '\b': buffer_append(buffer, "\\b"); break;
            case '\f': buffer_append(buffer, "\\f"); break;
            case '\n': buffer_append(buffer, "\\n"); break;
            case '\r': buffer_append(buffer, "\\r"); break;
            case '\t': buffer_append(buffer, "\\t"); break;
            default:
                if (character < 0x20) buffer_printf(buffer, "\\u%04x", character);
                else buffer_append_n(buffer, (const char *)&character, 1);
        }
    }
    buffer_append(buffer, "\"");
}

static void json_field(StringBuffer *buffer, const char *name, const char *value, bool comma) {
    json_string(buffer, name); buffer_append(buffer, ":"); json_string(buffer, value);
    if (comma) buffer_append(buffer, ",");
}

static void endpoint_json(StringBuffer *buffer, const UsbEndpoint *endpoint) {
    buffer_append(buffer, "{");
    json_field(buffer, "sys_name", endpoint->sys_name, true);
    json_field(buffer, "address", endpoint->address, true);
    json_field(buffer, "direction", endpoint->direction, true);
    json_field(buffer, "transfer_type", endpoint->transfer_type, true);
    json_field(buffer, "max_packet_size", endpoint->max_packet_size, true);
    json_field(buffer, "interval", endpoint->interval, true);
    json_field(buffer, "attributes", endpoint->attributes, false);
    buffer_append(buffer, "}");
}

static void interface_json(StringBuffer *buffer, const UsbInterface *interface) {
    buffer_append(buffer, "{");
    json_field(buffer, "sys_name", interface->sys_name, true);
    json_field(buffer, "interface_number", interface->interface_number, true);
    json_field(buffer, "alternate_setting", interface->alternate_setting, true);
    json_field(buffer, "class_code", interface->class_code, true);
    json_field(buffer, "class_description", interface->class_description, true);
    json_field(buffer, "subclass_code", interface->subclass_code, true);
    json_field(buffer, "protocol_code", interface->protocol_code, true);
    json_field(buffer, "driver", interface->driver, true);
    json_field(buffer, "modalias", interface->modalias, true);
    json_string(buffer, "endpoints"); buffer_append(buffer, ":[");
    for (int index = 0; index < interface->endpoint_count; index++) {
        if (index) buffer_append(buffer, ",");
        endpoint_json(buffer, &interface->endpoints[index]);
    }
    buffer_append(buffer, "]}");
}

static void device_json(StringBuffer *buffer, const UsbDevice *device) {
    buffer_append(buffer, "{");
    json_field(buffer, "sys_name", device->sys_name, true);
    json_field(buffer, "sysfs_path", device->sysfs_path, true);
    if (*device->parent_key) json_field(buffer, "parent_key", device->parent_key, true);
    else { json_string(buffer, "parent_key"); buffer_append(buffer, ":null,"); }
    json_field(buffer, "bus_number", device->bus_number, true);
    json_field(buffer, "device_number", device->device_number, true);
    json_field(buffer, "device_path", device->device_path, true);
    json_field(buffer, "port_chain", device->port_chain, true);
    json_field(buffer, "vendor_id", device->vendor_id, true);
    json_field(buffer, "product_id", device->product_id, true);
    json_field(buffer, "manufacturer", device->manufacturer, true);
    json_field(buffer, "product", device->product, true);
    json_field(buffer, "serial", device->serial, true);
    json_field(buffer, "usb_version", device->usb_version, true);
    json_field(buffer, "device_version", device->device_version, true);
    json_field(buffer, "speed", device->speed, true);
    json_field(buffer, "speed_description", device->speed_description, true);
    json_field(buffer, "device_class", device->device_class, true);
    json_field(buffer, "class_description", device->class_description, true);
    json_field(buffer, "device_subclass", device->device_subclass, true);
    json_field(buffer, "device_protocol", device->device_protocol, true);
    json_field(buffer, "max_packet_size_0", device->max_packet_size_0, true);
    json_field(buffer, "configuration_count", device->configuration_count, true);
    json_field(buffer, "active_configuration", device->active_configuration, true);
    json_field(buffer, "max_children", device->max_children, true);
    json_field(buffer, "max_power", device->max_power, true);
    json_string(buffer, "max_power_ma"); buffer_printf(buffer, ":%d,", device->max_power_ma);
    json_field(buffer, "power_mode", device->power_mode, true);
    json_string(buffer, "remote_wakeup"); buffer_append(buffer, device->remote_wakeup ? ":true," : ":false,");
    json_field(buffer, "authorized", device->authorized, true);
    json_field(buffer, "removable", device->removable, true);
    json_field(buffer, "driver", device->driver, true);
    json_string(buffer, "is_root_hub"); buffer_append(buffer, device->is_root_hub ? ":true," : ":false,");
    json_string(buffer, "interfaces"); buffer_append(buffer, ":[");
    for (int index = 0; index < device->interface_count; index++) {
        if (index) buffer_append(buffer, ",");
        interface_json(buffer, &device->interfaces[index]);
    }
    buffer_append(buffer, "]}");
}

static char *devices_report_json(size_t *length) {
    UsbDevice *devices = calloc(MAX_DEVICES, sizeof(*devices));
    if (!devices) { perror("calloc"); return NULL; }
    char error[512] = "";
    int count = scan_devices(devices, MAX_DEVICES, error, sizeof(error));
    StringBuffer buffer; buffer_init(&buffer);
    if (count < 0) {
        buffer_append(&buffer, "{\"application\":\"mknk USB Viewer Portable\",\"device_count\":0,\"devices\":[],\"error\":");
        json_string(&buffer, error);
        buffer_append(&buffer, "}");
    } else {
        char timestamp[64];
        time_t now = time(NULL);
        struct tm local;
        localtime_r(&now, &local);
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%S%z", &local);
        struct utsname system_info;
        memset(&system_info, 0, sizeof(system_info));
        uname(&system_info);
        buffer_append(&buffer, "{");
        json_field(&buffer, "application", "mknk USB Viewer Portable", true);
        json_field(&buffer, "version", APP_VERSION, true);
        json_field(&buffer, "generated_at", timestamp, true);
        json_string(&buffer, "system"); buffer_append(&buffer, ":{");
        json_field(&buffer, "kernel", system_info.release, true);
        json_field(&buffer, "machine", system_info.machine, false);
        buffer_append(&buffer, "},");
        json_string(&buffer, "device_count"); buffer_printf(&buffer, ":%d,", count);
        json_string(&buffer, "devices"); buffer_append(&buffer, ":[");
        for (int index = 0; index < count; index++) {
            if (index) buffer_append(&buffer, ",");
            device_json(&buffer, &devices[index]);
        }
        buffer_append(&buffer, "]");
        if (*error) { buffer_append(&buffer, ","); json_field(&buffer, "warning", error, false); }
        buffer_append(&buffer, "}");
    }
    free(devices);
    *length = buffer.len;
    return buffer.data;
}

static bool command_exists(const char *name) {
    const char *path = getenv("PATH");
    if (!path) return false;
    char *copy = strdup(path);
    if (!copy) return false;
    bool found = false;
    for (char *save = NULL, *part = strtok_r(copy, ":", &save); part; part = strtok_r(NULL, ":", &save)) {
        char candidate[PATH_MAX];
        snprintf(candidate, sizeof(candidate), "%s/%s", part, name);
        if (access(candidate, X_OK) == 0) { found = true; break; }
    }
    free(copy);
    return found;
}

static uint16_t little_endian_16(const unsigned char *bytes) {
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static const char *descriptor_type_name(unsigned char type) {
    switch (type) {
        case 0x01: return "Device Descriptor";
        case 0x02: return "Configuration Descriptor";
        case 0x03: return "String Descriptor";
        case 0x04: return "Interface Descriptor";
        case 0x05: return "Endpoint Descriptor";
        case 0x06: return "Device Qualifier Descriptor";
        case 0x07: return "Other-Speed Configuration Descriptor";
        case 0x08: return "Interface Power Descriptor";
        case 0x09: return "OTG Descriptor";
        case 0x0a: return "Debug Descriptor";
        case 0x0b: return "Interface Association Descriptor";
        case 0x0f: return "BOS Descriptor";
        case 0x10: return "Device Capability Descriptor";
        case 0x21: return "HID Descriptor";
        case 0x29: return "Hub Descriptor";
        case 0x2a: return "SuperSpeed Hub Descriptor";
        case 0x30: return "SuperSpeed Endpoint Companion Descriptor";
        default: return "Unknown Descriptor";
    }
}

static char *built_in_descriptors(const char *device_path) {
    char path[PATH_MAX];
    path_join(path, sizeof(path), device_path, "descriptors");
    int descriptor = open(path, O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) {
        StringBuffer unavailable; buffer_init(&unavailable);
        buffer_printf(&unavailable, "USB記述子を読み取れません: %s\n主要な識別情報は『概要』『IF・エンドポイント』『sysfs』で確認できます。", strerror(errno));
        return unavailable.data;
    }
    size_t capacity = 4096, length = 0;
    unsigned char *bytes = malloc(capacity);
    if (!bytes) { close(descriptor); return strdup("USB記述子用のメモリを確保できませんでした。"); }
    while (length < 256U * 1024U) {
        if (length == capacity) {
            capacity *= 2;
            unsigned char *larger = realloc(bytes, capacity);
            if (!larger) break;
            bytes = larger;
        }
        ssize_t count = read(descriptor, bytes + length, capacity - length);
        if (count <= 0) break;
        length += (size_t)count;
    }
    close(descriptor);
    StringBuffer output; buffer_init(&output);
    buffer_append(&output, "USB記述子 — 内蔵パーサー（追加パッケージ不要）\n");
    buffer_printf(&output, "読み取りサイズ: %zu bytes\n\n", length);
    if (length == 0) {
        buffer_append(&output, "記述子データは空です。");
        free(bytes);
        return output.data;
    }
    size_t offset = 0;
    int index = 1;
    while (offset + 2 <= length) {
        unsigned int descriptor_length = bytes[offset];
        unsigned int type = bytes[offset + 1];
        if (descriptor_length < 2 || offset + descriptor_length > length) {
            buffer_printf(&output, "[%d] オフセット 0x%04zx: 壊れた、または途中で切れた記述子です (bLength=%u)。\n", index, offset, descriptor_length);
            break;
        }
        const unsigned char *value = bytes + offset;
        buffer_printf(&output, "[%d] %s\n", index, descriptor_type_name((unsigned char)type));
        buffer_printf(&output, "  Offset              0x%04zx\n", offset);
        buffer_printf(&output, "  bLength             %u\n", descriptor_length);
        buffer_printf(&output, "  bDescriptorType     0x%02x\n", type);
        if (type == 0x01 && descriptor_length >= 18) {
            buffer_printf(&output, "  bcdUSB              0x%04x\n", little_endian_16(value + 2));
            buffer_printf(&output, "  bDeviceClass        0x%02x (%s)\n", value[4], usb_class_name((char[3]){ "0123456789abcdef"[value[4] >> 4], "0123456789abcdef"[value[4] & 15], '\0' }));
            buffer_printf(&output, "  bDeviceSubClass     0x%02x\n", value[5]);
            buffer_printf(&output, "  bDeviceProtocol     0x%02x\n", value[6]);
            buffer_printf(&output, "  bMaxPacketSize0     %u\n", value[7]);
            buffer_printf(&output, "  idVendor            0x%04x\n", little_endian_16(value + 8));
            buffer_printf(&output, "  idProduct           0x%04x\n", little_endian_16(value + 10));
            buffer_printf(&output, "  bcdDevice           0x%04x\n", little_endian_16(value + 12));
            buffer_printf(&output, "  iManufacturer       %u\n", value[14]);
            buffer_printf(&output, "  iProduct            %u\n", value[15]);
            buffer_printf(&output, "  iSerialNumber       %u\n", value[16]);
            buffer_printf(&output, "  bNumConfigurations  %u\n", value[17]);
        } else if ((type == 0x02 || type == 0x07) && descriptor_length >= 9) {
            buffer_printf(&output, "  wTotalLength        %u\n", little_endian_16(value + 2));
            buffer_printf(&output, "  bNumInterfaces      %u\n", value[4]);
            buffer_printf(&output, "  bConfigurationValue %u\n", value[5]);
            buffer_printf(&output, "  iConfiguration      %u\n", value[6]);
            buffer_printf(&output, "  bmAttributes        0x%02x\n", value[7]);
            buffer_printf(&output, "  bMaxPower (raw)     %u\n", value[8]);
        } else if (type == 0x04 && descriptor_length >= 9) {
            char class_code[3] = {"0123456789abcdef"[value[5] >> 4], "0123456789abcdef"[value[5] & 15], '\0'};
            buffer_printf(&output, "  bInterfaceNumber    %u\n", value[2]);
            buffer_printf(&output, "  bAlternateSetting   %u\n", value[3]);
            buffer_printf(&output, "  bNumEndpoints       %u\n", value[4]);
            buffer_printf(&output, "  bInterfaceClass     0x%02x (%s)\n", value[5], usb_class_name(class_code));
            buffer_printf(&output, "  bInterfaceSubClass  0x%02x\n", value[6]);
            buffer_printf(&output, "  bInterfaceProtocol  0x%02x\n", value[7]);
            buffer_printf(&output, "  iInterface          %u\n", value[8]);
        } else if (type == 0x05 && descriptor_length >= 7) {
            buffer_printf(&output, "  bEndpointAddress    0x%02x (%s)\n", value[2], (value[2] & 0x80) ? "IN" : "OUT");
            buffer_printf(&output, "  bmAttributes        0x%02x (%s)\n", value[3], endpoint_type(value[3]));
            buffer_printf(&output, "  wMaxPacketSize      0x%04x\n", little_endian_16(value + 4));
            buffer_printf(&output, "  bInterval           %u\n", value[6]);
        } else if (type == 0x0b && descriptor_length >= 8) {
            buffer_printf(&output, "  bFirstInterface     %u\n", value[2]);
            buffer_printf(&output, "  bInterfaceCount     %u\n", value[3]);
            buffer_printf(&output, "  bFunctionClass      0x%02x\n", value[4]);
            buffer_printf(&output, "  bFunctionSubClass   0x%02x\n", value[5]);
            buffer_printf(&output, "  bFunctionProtocol   0x%02x\n", value[6]);
        } else if (type == 0x0f && descriptor_length >= 5) {
            buffer_printf(&output, "  wTotalLength        %u\n", little_endian_16(value + 2));
            buffer_printf(&output, "  bNumDeviceCaps      %u\n", value[4]);
        } else if (type == 0x21 && descriptor_length >= 9) {
            buffer_printf(&output, "  bcdHID              0x%04x\n", little_endian_16(value + 2));
            buffer_printf(&output, "  bCountryCode        %u\n", value[4]);
            buffer_printf(&output, "  bNumDescriptors     %u\n", value[5]);
            buffer_printf(&output, "  Report type/length  0x%02x / %u\n", value[6], little_endian_16(value + 7));
        } else if (type == 0x30 && descriptor_length >= 6) {
            buffer_printf(&output, "  bMaxBurst           %u\n", value[2]);
            buffer_printf(&output, "  bmAttributes        0x%02x\n", value[3]);
            buffer_printf(&output, "  wBytesPerInterval   %u\n", little_endian_16(value + 4));
        }
        buffer_append(&output, "  Raw                 ");
        for (unsigned int byte = 0; byte < descriptor_length; byte++) buffer_printf(&output, "%02x%s", value[byte], byte + 1 == descriptor_length ? "" : " ");
        buffer_append(&output, "\n\n");
        offset += descriptor_length;
        index++;
    }
    if (offset < length) buffer_printf(&output, "未解析データ: %zu bytes\n", length - offset);
    free(bytes);
    return output.data;
}

static char *run_capture(char *const arguments[], int timeout_seconds) {
    if (!command_exists(arguments[0])) {
        StringBuffer missing; buffer_init(&missing);
        if (strcmp(arguments[0], "lsusb") == 0) buffer_append(&missing, "lsusbは見つかりませんが、主要情報はsysfsから取得済みです。必要な場合だけ『usbutils』を導入してください。");
        else buffer_printf(&missing, "%s が見つかりません。", arguments[0]);
        return missing.data;
    }
    int pipe_descriptors[2];
    if (pipe(pipe_descriptors) != 0) return strdup("外部情報用パイプを作成できませんでした。");
    pid_t child = fork();
    if (child == 0) {
        close(pipe_descriptors[0]);
        dup2(pipe_descriptors[1], STDOUT_FILENO);
        dup2(pipe_descriptors[1], STDERR_FILENO);
        close(pipe_descriptors[1]);
        setenv("LC_ALL", "C", 1);
        execvp(arguments[0], arguments);
        dprintf(STDOUT_FILENO, "%s を実行できません: %s\n", arguments[0], strerror(errno));
        _exit(127);
    }
    close(pipe_descriptors[1]);
    if (child < 0) { close(pipe_descriptors[0]); return strdup("外部情報プロセスを開始できませんでした。"); }
    fcntl(pipe_descriptors[0], F_SETFL, fcntl(pipe_descriptors[0], F_GETFL) | O_NONBLOCK);
    StringBuffer output; buffer_init(&output);
    struct timespec started;
    clock_gettime(CLOCK_MONOTONIC, &started);
    bool exited = false, eof = false, timed_out = false;
    int status = 0;
    while (!exited || !eof) {
        struct pollfd descriptor = {.fd = pipe_descriptors[0], .events = POLLIN | POLLHUP};
        poll(&descriptor, 1, 100);
        if (descriptor.revents & (POLLIN | POLLHUP)) {
            char chunk[4096];
            for (;;) {
                ssize_t count = read(pipe_descriptors[0], chunk, sizeof(chunk));
                if (count > 0) {
                    size_t room = output.len < MAX_COMMAND_OUTPUT ? MAX_COMMAND_OUTPUT - output.len : 0;
                    if ((size_t)count > room) count = (ssize_t)room;
                    if (count > 0) buffer_append_n(&output, chunk, (size_t)count);
                } else {
                    if (count == 0) eof = true;
                    break;
                }
            }
        }
        if (!exited) {
            pid_t result = waitpid(child, &status, WNOHANG);
            if (result == child) exited = true;
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (!exited && now.tv_sec - started.tv_sec >= timeout_seconds) {
            kill(child, SIGKILL);
            waitpid(child, &status, 0);
            exited = true;
            timed_out = true;
        }
        if (exited && eof) break;
    }
    close(pipe_descriptors[0]);
    trim_text(output.data);
    output.len = strlen(output.data);
    if (timed_out) buffer_append(&output, "\n\n処理がタイムアウトしたため停止しました。");
    if (output.len == 0) buffer_append(&output, "情報は返されませんでした。");
    return output.data;
}

static bool safe_device_key(const char *key) {
    if (!key || !*key || strlen(key) >= 64) return false;
    for (const unsigned char *position = (const unsigned char *)key; *position; position++) {
        if (!isalnum(*position) && *position != '-' && *position != '.' && *position != '_') return false;
    }
    return true;
}

static UsbDevice *find_device(UsbDevice *devices, int count, const char *key) {
    for (int index = 0; index < count; index++) if (strcmp(devices[index].sys_name, key) == 0) return &devices[index];
    return NULL;
}

static void sysfs_attributes_json(StringBuffer *buffer, const char *device_path) {
    buffer_append(buffer, "{");
    DIR *directory = opendir(device_path);
    bool first = true;
    if (directory) {
        struct dirent *entry;
        while ((entry = readdir(directory)) != NULL) {
            if (entry->d_name[0] == '.' || strcmp(entry->d_name, "descriptors") == 0) continue;
            char path[PATH_MAX];
            path_join(path, sizeof(path), device_path, entry->d_name);
            struct stat information;
            if (stat(path, &information) != 0 || S_ISDIR(information.st_mode) || information.st_size > 65536) continue;
            char value[8193];
            if (!read_attribute(device_path, entry->d_name, value, sizeof(value)) || !*value) continue;
            if (!first) buffer_append(buffer, ",");
            first = false;
            json_field(buffer, entry->d_name, value, false);
        }
        closedir(directory);
    }
    buffer_append(buffer, "}");
}

static char *details_json(const char *key, size_t *length) {
    StringBuffer buffer; buffer_init(&buffer);
    if (!safe_device_key(key)) {
        buffer_append(&buffer, "{\"error\":\"無効なデバイス識別子です。\"}");
        *length = buffer.len; return buffer.data;
    }
    UsbDevice *devices = calloc(MAX_DEVICES, sizeof(*devices));
    if (!devices) { free(buffer.data); return NULL; }
    char error[256] = "";
    int count = scan_devices(devices, MAX_DEVICES, error, sizeof(error));
    UsbDevice *device = count >= 0 ? find_device(devices, count, key) : NULL;
    if (!device) {
        buffer_append(&buffer, "{\"error\":\"USBデバイスは既に取り外されたか、見つかりません。\"}");
        free(devices); *length = buffer.len; return buffer.data;
    }
    char direct_path[PATH_MAX];
    path_join(direct_path, sizeof(direct_path), g_sysfs_root, device->sys_name);
    char *built_in = built_in_descriptors(direct_path);
    char selector[32];
    snprintf(selector, sizeof(selector), "%03d:%03d", atoi(device->bus_number), atoi(device->device_number));
    char *lsusb_arguments[] = {"lsusb", "-v", "-s", selector, NULL};
    char path_argument[PATH_MAX + 16];
    snprintf(path_argument, sizeof(path_argument), "--path=%s", device->sysfs_path);
    char *udev_arguments[] = {"udevadm", "info", "--query=property", path_argument, NULL};
    char *lsusb = NULL;
    if (command_exists("lsusb")) {
        char *extra = run_capture(lsusb_arguments, 8);
        StringBuffer combined; buffer_init(&combined);
        buffer_append(&combined, built_in ? built_in : "");
        buffer_append(&combined, "\n\n────────────────────────────────────────\nlsusb -v 追加情報\n────────────────────────────────────────\n");
        buffer_append(&combined, extra ? extra : "取得できませんでした。");
        lsusb = combined.data;
        free(extra);
    } else {
        lsusb = built_in ? strdup(built_in) : strdup("USB記述子を取得できませんでした。");
    }
    char *udev = run_capture(udev_arguments, 5);
    buffer_append(&buffer, "{");
    json_field(&buffer, "lsusb", lsusb ? lsusb : "取得できませんでした。", true);
    json_field(&buffer, "udev", udev ? udev : "取得できませんでした。", true);
    json_string(&buffer, "sysfs"); buffer_append(&buffer, ":");
    sysfs_attributes_json(&buffer, direct_path);
    buffer_append(&buffer, "}");
    free(built_in); free(lsusb); free(udev); free(devices);
    *length = buffer.len;
    return buffer.data;
}

static bool send_all(int socket_descriptor, const void *data, size_t length) {
    const char *position = (const char *)data;
    while (length > 0) {
        ssize_t sent = send(socket_descriptor, position, length, MSG_NOSIGNAL);
        if (sent < 0) { if (errno == EINTR) continue; return false; }
        position += sent;
        length -= (size_t)sent;
    }
    return true;
}

static void send_response(int client, int status, const char *status_text, const char *content_type, const void *body, size_t length) {
    char header[2048];
    int header_length = snprintf(header, sizeof(header),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store, max-age=0\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Referrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: default-src 'self'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src 'self' data:; connect-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'\r\n"
        "Connection: close\r\n\r\n",
        status, status_text, content_type, length);
    send_all(client, header, (size_t)header_length);
    if (length) send_all(client, body, length);
}

static bool token_is_valid(const char *request, const char *token) {
    const char *position = request;
    const char *name = "X-Mknk-Token:";
    size_t name_length = strlen(name);
    while ((position = strcasestr(position, name)) != NULL) {
        if (position == request || position[-1] == '\n') {
            position += name_length;
            while (*position == ' ' || *position == '\t') position++;
            size_t value_length = strcspn(position, "\r\n");
            return value_length == strlen(token) && strncmp(position, token, value_length) == 0;
        }
        position += name_length;
    }
    return false;
}

static int hex_value(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

static void url_decode(const char *input, char *output, size_t size) {
    size_t written = 0;
    while (*input && written + 1 < size) {
        if (*input == '%' && input[1] && input[2]) {
            int high = hex_value(input[1]), low = hex_value(input[2]);
            if (high >= 0 && low >= 0) { output[written++] = (char)((high << 4) | low); input += 3; continue; }
        }
        output[written++] = *input == '+' ? ' ' : *input;
        input++;
    }
    output[written] = '\0';
}

static void handle_client(int client, const char *token) {
    char request[65536];
    size_t used = 0;
    while (used + 1 < sizeof(request)) {
        ssize_t count = recv(client, request + used, sizeof(request) - used - 1, 0);
        if (count <= 0) break;
        used += (size_t)count;
        request[used] = '\0';
        if (strstr(request, "\r\n\r\n")) break;
    }
    request[used] = '\0';
    char method[16] = "", target[2048] = "";
    if (sscanf(request, "%15s %2047s", method, target) != 2) {
        const char *message = "Bad Request";
        send_response(client, 400, "Bad Request", "text/plain; charset=utf-8", message, strlen(message));
        return;
    }
    if (strcmp(target, "/") == 0 || strncmp(target, "/?", 2) == 0) {
        size_t html_length = (size_t)(_binary_ui_html_end - _binary_ui_html_start);
        send_response(client, 200, "OK", "text/html; charset=utf-8", _binary_ui_html_start, html_length);
        return;
    }
    if (strcmp(target, "/favicon.ico") == 0) {
        send_response(client, 204, "No Content", "image/x-icon", "", 0);
        return;
    }
    if (strncmp(target, "/api/", 5) != 0) {
        const char *message = "Not Found";
        send_response(client, 404, "Not Found", "text/plain; charset=utf-8", message, strlen(message));
        return;
    }
    if (!token_is_valid(request, token)) {
        const char *message = "{\"error\":\"Unauthorized\"}";
        send_response(client, 403, "Forbidden", "application/json; charset=utf-8", message, strlen(message));
        return;
    }
    if (strcmp(method, "GET") == 0 && strcmp(target, "/api/devices") == 0) {
        size_t length = 0;
        char *json = devices_report_json(&length);
        if (!json) { const char *message = "{\"error\":\"メモリ不足\"}"; send_response(client, 500, "Internal Server Error", "application/json; charset=utf-8", message, strlen(message)); return; }
        send_response(client, 200, "OK", "application/json; charset=utf-8", json, length);
        free(json);
        return;
    }
    if (strcmp(method, "GET") == 0 && strncmp(target, "/api/details?key=", 17) == 0) {
        char key[128];
        url_decode(target + 17, key, sizeof(key));
        char *separator = strchr(key, '&'); if (separator) *separator = '\0';
        size_t length = 0;
        char *json = details_json(key, &length);
        if (!json) { const char *message = "{\"error\":\"メモリ不足\"}"; send_response(client, 500, "Internal Server Error", "application/json; charset=utf-8", message, strlen(message)); return; }
        send_response(client, 200, "OK", "application/json; charset=utf-8", json, length);
        free(json);
        return;
    }
    if (strcmp(method, "POST") == 0 && strcmp(target, "/api/quit") == 0) {
        const char *message = "{\"status\":\"stopped\"}";
        send_response(client, 200, "OK", "application/json; charset=utf-8", message, strlen(message));
        g_running = 0;
        return;
    }
    const char *message = "{\"error\":\"Not Found\"}";
    send_response(client, 404, "Not Found", "application/json; charset=utf-8", message, strlen(message));
}

static void create_token(char token[33]) {
    unsigned char random_bytes[16];
    int descriptor = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    ssize_t count = descriptor >= 0 ? read(descriptor, random_bytes, sizeof(random_bytes)) : -1;
    if (descriptor >= 0) close(descriptor);
    if (count != (ssize_t)sizeof(random_bytes)) {
        uint64_t fallback = ((uint64_t)time(NULL) << 32) ^ (uint64_t)getpid() ^ (uintptr_t)&descriptor;
        for (size_t index = 0; index < sizeof(random_bytes); index++) { fallback = fallback * 6364136223846793005ULL + 1; random_bytes[index] = (unsigned char)(fallback >> 32); }
    }
    for (size_t index = 0; index < sizeof(random_bytes); index++) snprintf(token + index * 2, 3, "%02x", random_bytes[index]);
    token[32] = '\0';
}

static void open_browser(const char *url) {
    pid_t child = fork();
    if (child != 0) return;
    setsid();
    int null_descriptor = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null_descriptor >= 0) { dup2(null_descriptor, STDOUT_FILENO); dup2(null_descriptor, STDERR_FILENO); close(null_descriptor); }
    execlp("xdg-open", "xdg-open", url, (char *)NULL);
    execlp("gio", "gio", "open", url, (char *)NULL);
    execlp("sensible-browser", "sensible-browser", url, (char *)NULL);
    _exit(127);
}

static void handle_signal(int signal_number) {
    (void)signal_number;
    g_running = 0;
}

static int run_server(bool launch_browser) {
    int server = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (server < 0) { perror("socket"); return 2; }
    int enabled = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(server, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(server, 16) != 0) {
        perror("bind/listen"); close(server); return 2;
    }
    socklen_t address_length = sizeof(address);
    getsockname(server, (struct sockaddr *)&address, &address_length);
    char token[33]; create_token(token);
    char url[256];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/?token=%s", (unsigned)ntohs(address.sin_port), token);
    printf("mknk USB Viewer Portable %s\n%s\n終了するには画面右上の『終了』を押してください。\n", APP_VERSION, url);
    fflush(stdout);
    if (launch_browser) open_browser(url);

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    time_t last_activity = time(NULL);
    while (g_running) {
        while (waitpid(-1, NULL, WNOHANG) > 0) { }
        struct pollfd listener = {.fd = server, .events = POLLIN};
        int ready = poll(&listener, 1, 1000);
        if (ready < 0) { if (errno == EINTR) continue; perror("poll"); break; }
        if (ready == 0) {
            /* The page refreshes every 2.5 seconds.  If the tab was closed
               without the Exit button, leave no forgotten background task. */
            if (time(NULL) - last_activity >= 90) break;
            continue;
        }
        if (!(listener.revents & POLLIN)) continue;
        int client = accept4(server, NULL, NULL, SOCK_CLOEXEC);
        if (client < 0) { if (errno == EINTR) continue; perror("accept"); break; }
        struct timeval timeout = {.tv_sec = 12, .tv_usec = 0};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        handle_client(client, token);
        close(client);
        last_activity = time(NULL);
    }
    close(server);
    return 0;
}

static void print_help(const char *program) {
    printf("mknk USB Viewer Portable %s\n\n", APP_VERSION);
    printf("使用法: %s [オプション]\n", program);
    printf("  --json        GUIを開かずUSB情報をJSONで表示\n");
    printf("  --no-browser  ブラウザーを自動で開かずURLだけ表示\n");
    printf("  --version     バージョン表示\n");
    printf("  --help        このヘルプ\n");
}

int main(int argc, char **argv) {
    bool launch_browser = true;
    bool output_json = false;
    const char *custom_root = getenv("MKNK_USB_SYSFS_ROOT");
    if (custom_root && custom_root[0] == '/') copy_text(g_sysfs_root, sizeof(g_sysfs_root), custom_root);
    for (int index = 1; index < argc; index++) {
        if (strcmp(argv[index], "--json") == 0) output_json = true;
        else if (strcmp(argv[index], "--no-browser") == 0) launch_browser = false;
        else if (strcmp(argv[index], "--version") == 0) { printf("mknk-usb-viewer-portable %s\n", APP_VERSION); return 0; }
        else if (strcmp(argv[index], "--help") == 0 || strcmp(argv[index], "-h") == 0) { print_help(argv[0]); return 0; }
        else { fprintf(stderr, "不明なオプション: %s\n", argv[index]); print_help(argv[0]); return 2; }
    }
    if (output_json) {
        size_t length = 0;
        char *json = devices_report_json(&length);
        if (!json) return 2;
        fwrite(json, 1, length, stdout);
        fputc('\n', stdout);
        free(json);
        return 0;
    }
    return run_server(launch_browser);
}
