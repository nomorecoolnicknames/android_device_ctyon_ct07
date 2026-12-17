#include "NvRAMAgentClient.h"
#include "ct07_nvram_identity.h"

#include <android/log.h>
#include <binder/IServiceManager.h>
#include <cutils/properties.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NVRAM_LOG(...) __android_log_print(ANDROID_LOG_DEBUG, "NVRAM", __VA_ARGS__)

using namespace android;

#define BOOT_MODE_PATH "/sys/class/BOOT/BOOT/boot/boot_mode"

sp<INvRAMAgent> NvRAMAgentClient::sNvRAMAgentService;
pthread_mutex_t NvRAMAgentClient::sMutex = PTHREAD_MUTEX_INITIALIZER;
sp<NvRAMAgentClient::DeathNotifier> NvRAMAgentClient::sDeathNotifier;

NvRAMAgentClient::DeathNotifier::DeathNotifier()
{
    NVRAM_LOG("DeathNotifier()");
}

NvRAMAgentClient::DeathNotifier::~DeathNotifier()
{
    NVRAM_LOG("~DeathNotifier()");
}

void NvRAMAgentClient::DeathNotifier::binderDied(
    const wp<IBinder>& who)
{
    (void)who;
    pthread_mutex_lock(&sMutex);
    if (sNvRAMAgentService != NULL)
        sNvRAMAgentService.clear();
    NVRAM_LOG("NvRAMAgent server died!");
    pthread_mutex_unlock(&sMutex);
}

NvRAMAgentClient::NvRAMAgentClient()
{
    NVRAM_LOG("NvRAMAgentClient::NvRAMAgentClient()");
}

NvRAMAgentClient::~NvRAMAgentClient()
{
    NVRAM_LOG("NvRAMAgentClient::~NvRAMAgentClient()");
}

NvRAMAgentClient* NvRAMAgentClient::create()
{
    NVRAM_LOG("NvRAMAgentClient::create()");
    return new NvRAMAgentClient();
}

sp<INvRAMAgent>& NvRAMAgentClient::getNvRAMAgentService()
{
    pthread_mutex_lock(&sMutex);
    if (sNvRAMAgentService == NULL) {
        sp<IServiceManager> sm = defaultServiceManager();
        sp<IBinder> binder;
        if (sm != NULL)
            binder = sm->getService(String16("NvRAMAgent"));
        if (binder != NULL) {
            NVRAM_LOG("getNvRAMAgentService success");
            if (sDeathNotifier == NULL)
                sDeathNotifier = new DeathNotifier();
            binder->linkToDeath(sDeathNotifier);
            sNvRAMAgentService = INvRAMAgent::asInterface(binder);
        } else {
            NVRAM_LOG("NvRAMAgentService not published.");
        }
    }
    pthread_mutex_unlock(&sMutex);
    return sNvRAMAgentService;
}

static int get_boot_mode()
{
    int fd = open(BOOT_MODE_PATH, O_RDONLY);
    if (fd < 0) {
        NVRAM_LOG("fail to open: %s,%s", BOOT_MODE_PATH, strerror(errno));
        return -1;
    }
    char buf[4] = { '0', 0, 0, 0 };
    int n = read(fd, buf, 3);
    close(fd);
    if (n == 0) {
        NVRAM_LOG("could not read boot mode sys file:%s", strerror(errno));
        return -1;
    }
    int mode = 0;
    sscanf(buf, "%d", &mode);
    NVRAM_LOG("get_boot_mode: the mode=%d\n", mode);
    if (mode < 0) {
        NVRAM_LOG("get_boot_mode failed:%s", strerror(errno));
        return -1;
    }
    return mode;
}

char* NvRAMAgentClient::readFile(int file_lid, int& size)
{
    NVRAM_LOG("NvRAMAgentClient::readFile():%d, size = %d", file_lid, size);
    int mode = get_boot_mode();
    if (mode < 0) {
        NVRAM_LOG("get_boot_mode failed:%s", strerror(errno));
        return NULL;
    }
    if (mode == 0 || mode == 7) {
        sp<INvRAMAgent>& agent = getNvRAMAgentService();
        if (agent == NULL) {
            size = 0;
            NVRAM_LOG("getNvRAMAgentService failed");
            return NULL;
        }
        NVRAM_LOG("getNvRAMAgentService success");
        char* buf = agent->readFile(file_lid, &size);
        NVRAM_LOG("readFile:buf = %p, size = %d", (void*)buf, size);
        return buf;
    }

    int rec_size = 0, rec_num = 0;
    F_ID id = NVM_GetFileDesc(file_lid, &rec_size, &rec_num, true);
    if (id.iFileDesc == -1) {
        NVRAM_LOG("open file Error!");
        return NULL;
    }
    NVRAM_LOG("RecNum is :%d\n", rec_num);
    size = rec_size * rec_num;
    char* buf = (char*)malloc((size_t)size);
    if (!buf) {
        NVRAM_LOG("Malloc Error!");
        NVM_CloseFileDesc(id);
        return NULL;
    }
    if (read(id.iFileDesc, buf, (size_t)size) != size) {
        NVRAM_LOG("read File error!");
        NVM_CloseFileDesc(id);
        free(buf);
        return NULL;
    }
    if (!NVM_CloseFileDesc(id)) {
        NVRAM_LOG("Close file error!");
        free(buf);
        return NULL;
    }
    NVRAM_LOG("Read Done!Size is %d\n", size);
    return buf;
}

int NvRAMAgentClient::writeFile(int file_lid, int size, char* buf)
{
    NVRAM_LOG("NvRAMAgentClient::writeFile():%d, size = %d", file_lid, size);
    if (nvram_agent_is_identity_lid(file_lid)) {
        NVRAM_LOG("refusing write to identity record lid=%d", file_lid);
        return 0;
    }
    sp<INvRAMAgent>& agent = getNvRAMAgentService();
    if (agent == NULL) {
        NVRAM_LOG("getNvRAMAgentService failed");
        return 0;
    }
    NVRAM_LOG("getNvRAMAgentService success");
    return agent->writeFile(file_lid, size, buf);
}

int NvRAMAgentClient::writeFileEx(int file_lid, int rec_no, int size, char* buf)
{
    NVRAM_LOG("NvRAMAgentClient::writeFileEx():%d, size = %d", file_lid, size);
    if (nvram_agent_is_identity_lid(file_lid)) {
        NVRAM_LOG("refusing write to identity record lid=%d", file_lid);
        return 0;
    }
    sp<INvRAMAgent>& agent = getNvRAMAgentService();
    if (agent == NULL) {
        NVRAM_LOG("getNvRAMAgentService failed");
        return 0;
    }
    NVRAM_LOG("getNvRAMAgentService success");
    return agent->writeFileEx(file_lid, rec_no, size, buf);
}

char* NvRAMAgentClient::readFileByName(char* filename, int& size)
{
    NVRAM_LOG("NvRAMAgentClient::readFileByName():%s, size = %d",
          filename ? filename : "(null)", size);
    sp<INvRAMAgent>& agent = getNvRAMAgentService();
    if (agent == NULL) {
        size = 0;
        NVRAM_LOG("getNvRAMAgentService failed");
        return NULL;
    }
    NVRAM_LOG("getNvRAMAgentService success");
    return agent->readFileByName(filename, &size);
}

int NvRAMAgentClient::writeFileByName(char* filename, int size, char* buf)
{
    NVRAM_LOG("NvRAMAgentClient::writeFileByName():%s, size = %d",
          filename ? filename : "(null)", size);
    if (nvram_agent_is_identity_name(filename)) {
        NVRAM_LOG("refusing write to identity record name=%s",
              filename ? filename : "(null)");
        return 0;
    }
    sp<INvRAMAgent>& agent = getNvRAMAgentService();
    if (agent == NULL) {
        NVRAM_LOG("getNvRAMAgentService failed");
        return 0;
    }
    NVRAM_LOG("getNvRAMAgentService success");
    return agent->writeFileByName(filename, size, buf);
}

int NvRAMAgentClient::getFileDesSize(int file_lid, int& size, int& rec_num)
{
    NVRAM_LOG("NvRAMAgentClient::getFileDesSize():%d", file_lid);
    sp<INvRAMAgent>& agent = getNvRAMAgentService();
    if (agent == NULL) {
        NVRAM_LOG("getNvRAMAgentService failed");
        return 0;
    }
    NVRAM_LOG("getNvRAMAgentService success");
    return agent->getFileDesSize(file_lid, &size, &rec_num);
}

template class android::sp<NvRAMAgentClient::DeathNotifier>;
