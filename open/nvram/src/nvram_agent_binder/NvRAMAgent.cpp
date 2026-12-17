#include "NvRAMAgent.h"
#include "ct07_nvram_identity.h"

#include <android/log.h>
#include <cutils/properties.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NVRAM_LOG(...) __android_log_print(ANDROID_LOG_DEBUG, "NVRAM", __VA_ARGS__)

using namespace android;

#define NVRAM_INIT_PROPERTY "service.nvram_init"

NvRAMAgent::NvRAMAgent()
{
    NVRAM_LOG("NvRAMAgent created");
}

NvRAMAgent::~NvRAMAgent()
{
}

/*
 * Three of the stock methods wait for the daemon to say NVRAM is ready before
 * they call libnvram: readFile, writeFile and writeFileEx (ten tries, 500 ms
 * apart, then proceed anyway).  readFileByName, writeFileByName and
 * getFileDesSize do not wait.  Measured from the blob: 0x2c62, 0x2fbc, 0x3146.
 */
static void wait_nvram_ready()
{
    char value[PROPERTY_VALUE_MAX];
    int tries = 10;
    for (;;) {
        property_get(NVRAM_INIT_PROPERTY, value, NULL);
        if (strcmp(value, "Ready") == 0)
            return;
        if (--tries == 0)
            return;
        usleep(500000);
    }
}

static char* read_lid(int file_lid, int* size, bool wait)
{
    if (wait)
        wait_nvram_ready();

    int rec_size = 0, rec_num = 0;
    F_ID id = NVM_GetFileDesc(file_lid, &rec_size, &rec_num, true);
    if (id.iFileDesc == -1) {
        NVRAM_LOG("open file Error!");
        return NULL;
    }
    NVRAM_LOG("RecNum is :%d\n", rec_num);
    int total = rec_size * rec_num;
    if (size)
        *size = total;
    char* buf = (char*)malloc((size_t)total);
    if (!buf) {
        NVRAM_LOG("Malloc Error!");
        if (!NVM_CloseFileDesc(id))
            NVRAM_LOG("close File error!");
        return NULL;
    }
    if (read(id.iFileDesc, buf, (size_t)total) != total) {
        NVRAM_LOG("read File error!");
        if (!NVM_CloseFileDesc(id))
            NVRAM_LOG("close File error!");
        free(buf);
        return NULL;
    }
    if (!NVM_CloseFileDesc(id)) {
        NVRAM_LOG("close File error!");
        free(buf);
        return NULL;
    }
    NVRAM_LOG("Read Done!Size is %d\n", total);
    return buf;
}

char* NvRAMAgent::readFile(int file_lid, int* size)
{
    NVRAM_LOG("NvRAMAgent readFile ");
    return read_lid(file_lid, size, true);
}

char* NvRAMAgent::readFileByName(char* filename, int* size)
{
    int lid = NVM_GetLIDByName(filename);
    if (lid < 0) {
        NVRAM_LOG("Get LID by name fail! %s\n", filename ? filename : "(null)");
        return NULL;
    }
    return read_lid(lid, size, false);
}

int NvRAMAgent::getFileDesSize(int file_lid, int* size, int* rec_num)
{
    int rec_size = 0, count = 0;
    F_ID id = NVM_GetFileDesc(file_lid, &rec_size, &count, true);
    if (id.iFileDesc == -1) {
        NVRAM_LOG("open file Error!");
        return 0;
    }
    if (size)
        *size = rec_size;
    if (rec_num)
        *rec_num = count;
    NVRAM_LOG("RecNum is :%d\n", count);
    if (!NVM_CloseFileDesc(id)) {
        NVRAM_LOG("close File error!");
        return 0;
    }
    return 1;
}

int NvRAMAgent::writeFile(int file_lid, int size, char* buf)
{
    if (buf == NULL || size == 0)
        return 0;
    if (nvram_agent_is_identity_lid(file_lid)) {
        NVRAM_LOG("refusing write to identity record lid=%d", file_lid);
        return 0;
    }
    wait_nvram_ready();

    int rec_size = 1, rec_num = 0;
    F_ID id = NVM_GetFileDesc(file_lid, &rec_size, &rec_num, false);
    if (id.iFileDesc == -1) {
        NVRAM_LOG("open file Error!");
        return 0;
    }
    if (size != rec_size) {
        NVRAM_LOG("Input size (%d) and RecSize (%d) not match!", size, rec_size);
        NVM_CloseFileDesc(id);
        return 0;
    }
    NVRAM_LOG("RecNum is :%d\n", rec_num);
    int ret = 0;
    for (int i = 0; i < rec_num; i++) {
        ssize_t w = write(id.iFileDesc, buf, (size_t)size);
        if (w != size) {
            NVRAM_LOG("write file error!");
            NVM_CloseFileDesc(id);
            return (int)w;
        }
        ret = size;
    }
    if (!NVM_CloseFileDesc(id)) {
        NVRAM_LOG("close File error!");
        return 0;
    }
    NVRAM_LOG("Write file Done!\n");
    return ret;
}

int NvRAMAgent::writeFileEx(int file_lid, int rec_no, int size, char* buf)
{
    if (buf == NULL || size == 0)
        return 0;
    if (nvram_agent_is_identity_lid(file_lid)) {
        NVRAM_LOG("refusing write to identity record lid=%d", file_lid);
        return 0;
    }
    wait_nvram_ready();

    int rec_size = 1, rec_num = 0;
    F_ID id = NVM_GetFileDesc(file_lid, &rec_size, &rec_num, false);
    if (id.iFileDesc == -1) {
        NVRAM_LOG("open file Error!");
        return 0;
    }
    if (size != rec_size) {
        NVRAM_LOG("Input size (%d) and RecSize (%d) not match!", size, rec_size);
        NVM_CloseFileDesc(id);
        return 0;
    }
    NVRAM_LOG("RecNum is :%d\n", rec_num);
    NVRAM_LOG("input val rec_no =%d,size=%d, pRecSize=%d\n",
          rec_no, size, rec_size);
    off_t off = lseek(id.iFileDesc, (off_t)rec_no * rec_size, SEEK_SET);
    if (off == (off_t)-1) {
        NVRAM_LOG("lseek error! fail: %s\n", strerror(errno));
        NVM_CloseFileDesc(id);
        return 0;
    }
    ssize_t w = write(id.iFileDesc, buf, (size_t)size);
    if (w != size) {
        NVRAM_LOG("write file error!");
        NVM_CloseFileDesc(id);
        return (int)w;
    }
    if (!NVM_CloseFileDesc(id)) {
        NVRAM_LOG("close File error!");
        return 0;
    }
    NVRAM_LOG("Write file Done!\n");
    return size;
}

int NvRAMAgent::writeFileByName(char* filename, int size, char* buf)
{
    if (buf == NULL || size == 0)
        return 0;
    if (nvram_agent_is_identity_name(filename)) {
        NVRAM_LOG("refusing write to identity record name=%s",
              filename ? filename : "(null)");
        return 0;
    }
    int lid = NVM_GetLIDByName(filename);
    if (lid < 0) {
        NVRAM_LOG("Get LID by name fail!");
        return 0;
    }
    if (nvram_agent_is_identity_lid(lid)) {
        NVRAM_LOG("refusing write to identity record lid=%d name=%s", lid,
              filename ? filename : "(null)");
        return 0;
    }

    int rec_size = 1, rec_num = 0;
    F_ID id = NVM_GetFileDesc(lid, &rec_size, &rec_num, false);
    if (id.iFileDesc == -1) {
        NVRAM_LOG("open file Error!");
        return 0;
    }
    if (size != rec_size) {
        NVRAM_LOG("Input size (%d) and RecSize (%d) not match!", size, rec_size);
        NVM_CloseFileDesc(id);
        return 0;
    }
    NVRAM_LOG("RecNum is :%d\n", rec_num);
    for (int i = 0; i < rec_num; i++) {
        ssize_t w = write(id.iFileDesc, buf, (size_t)size);
        if (w != size) {
            NVRAM_LOG("write file error!");
            NVM_CloseFileDesc(id);
            return 0;
        }
    }
    if (!NVM_CloseFileDesc(id)) {
        NVRAM_LOG("close File error!");
        return 0;
    }
    NVRAM_LOG("Write file Done!\n");
    return 1;
}

static char* utf16_to_utf8_dup(const char16_t* str, size_t len)
{
    if (!str)
        return NULL;
    char* out = (char*)malloc(len * 3 + 1);
    if (!out)
        return NULL;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        uint32_t c = str[i];
        if (c < 0x80) {
            out[n++] = (char)c;
        } else if (c < 0x800) {
            out[n++] = (char)(0xc0 | (c >> 6));
            out[n++] = (char)(0x80 | (c & 0x3f));
        } else {
            out[n++] = (char)(0xe0 | (c >> 12));
            out[n++] = (char)(0x80 | ((c >> 6) & 0x3f));
            out[n++] = (char)(0x80 | (c & 0x3f));
        }
    }
    out[n] = 0;
    return out;
}

status_t NvRAMAgent::onTransact(uint32_t code, const Parcel& data,
                                Parcel* reply, uint32_t flags)
{
    switch (code) {
    case 1: {
        data.enforceInterface(INvRAMAgent::descriptor);
        int file_lid = data.readInt32();
        int size = 0;
        char* buf = readFile(file_lid, &size);
        if (!buf) {
            NVRAM_LOG("Read Error\n");
            reply->writeInt32(-1);
            return 0;
        }
        reply->writeInt32(0);
        reply->writeInt32(size);
        reply->write(buf, (size_t)size);
        NVRAM_LOG("readFile done!\n");
        free(buf);
        return 0;
    }
    case 2: {
        data.enforceInterface(INvRAMAgent::descriptor);
        int file_lid = data.readInt32();
        int size = data.readInt32();
        if (size == -1) {
            reply->writeInt32(-1);
            return 0;
        }
        char* buf = (char*)malloc((size_t)size);
        if (!buf) {
            NVRAM_LOG("Malloc Error!");
            reply->writeInt32(-1);
            return 0;
        }
        data.read(buf, (size_t)size);
        int ret = writeFile(file_lid, size, buf);
        if (ret <= 0) {
            reply->writeInt32(-1);
            free(buf);
            return 0;
        }
        NVRAM_LOG("writeFile done!\n");
        reply->writeInt32(0);
        reply->writeInt32(ret);
        free(buf);
        return 0;
    }
    case 3: {
        data.enforceInterface(INvRAMAgent::descriptor);
        size_t len = 0;
        const char16_t* s = data.readString16Inplace(&len);
        char* name = utf16_to_utf8_dup(s, len);
        if (!name) {
            NVRAM_LOG("Read Error filename==NULL\n");
            reply->writeInt32(-1);
            return 0;
        }
        NVRAM_LOG("TRANSACTION_readFile %s ", name);
        int size = 0;
        char* buf = readFileByName(name, &size);
        if (!buf) {
            NVRAM_LOG("Read Error\n");
            reply->writeInt32(-1);
            free(name);
            return 0;
        }
        reply->writeInt32(0);
        reply->writeInt32(size);
        reply->write(buf, (size_t)size);
        NVRAM_LOG("readFile done!\n");
        free(buf);
        free(name);
        return 0;
    }
    case 4: {
        data.enforceInterface(INvRAMAgent::descriptor);
        size_t len = 0;
        const char16_t* s = data.readString16Inplace(&len);
        char* name = utf16_to_utf8_dup(s, len);
        if (!name) {
            NVRAM_LOG("writeFileByName filename==NULL\n");
            reply->writeInt32(-1);
            return 0;
        }
        NVRAM_LOG("TRANSACTION_writeFile %s ", name);
        int size = data.readInt32();
        if (size == -1) {
            reply->writeInt32(-1);
            free(name);
            return 0;
        }
        char* buf = (char*)malloc((size_t)size);
        if (!buf) {
            NVRAM_LOG("Malloc Error!");
            reply->writeInt32(-1);
            free(name);
            return 0;
        }
        data.read(buf, (size_t)size);
        int ret = writeFileByName(name, size, buf);
        if (ret == 0) {
            reply->writeInt32(-1);
            free(buf);
            free(name);
            return 0;
        }
        NVRAM_LOG("writeFile done!\n");
        reply->writeInt32(0);
        reply->writeInt32(ret);
        free(buf);
        free(name);
        return 0;
    }
    case 5: {
        data.enforceInterface(INvRAMAgent::descriptor);
        int file_lid = data.readInt32();
        int size = 0;
        int rec_num = 0;
        int ret = getFileDesSize(file_lid, &size, &rec_num);
        if (ret == 0) {
            NVRAM_LOG("getFileDesSize Error\n");
            reply->writeInt32(-1);
            return 0;
        }
        reply->writeInt32(0);
        reply->writeInt32(size);
        reply->writeInt32(rec_num);
        NVRAM_LOG("getFileDesSize done!\n");
        return 0;
    }
    case 6: {
        data.enforceInterface(INvRAMAgent::descriptor);
        int file_lid = data.readInt32();
        int rec_no = data.readInt32();
        int size = data.readInt32();
        if (size == -1) {
            reply->writeInt32(-1);
            return 0;
        }
        char* buf = (char*)malloc((size_t)size);
        if (!buf) {
            NVRAM_LOG("Malloc Error!");
            reply->writeInt32(-1);
            return 0;
        }
        data.read(buf, (size_t)size);
        int ret = writeFileEx(file_lid, rec_no, size, buf);
        if (ret <= 0) {
            reply->writeInt32(-1);
            free(buf);
            return 0;
        }
        NVRAM_LOG("writeFileEx done!\n");
        reply->writeInt32(0);
        reply->writeInt32(ret);
        free(buf);
        return 0;
    }
    default:
        return BnInterface<INvRAMAgent>::onTransact(code, data, reply, flags);
    }
}
