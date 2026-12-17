#include "NvRAMAgent.h"

#include <android/log.h>
#include <binder/IPCThreadState.h>
#include <binder/IServiceManager.h>
#include <binder/ProcessState.h>
#include <stdlib.h>

#define NVRAM_LOG(...) __android_log_print(ANDROID_LOG_DEBUG, "NVRAM", __VA_ARGS__)

using namespace android;

static void register_agent_service()
{
    sp<IServiceManager> sm = defaultServiceManager();
    if (sm == NULL) {
        NVRAM_LOG("Haman, serviceManager not ready");
        exit(1);
    }
    sp<INvRAMAgent> agent = new NvRAMAgent();
    sp<IBinder> service = IInterface::asBinder(agent);
    status_t status = sm->addService(String16("NvRAMAgent"), service);
    if (status != 0) {
        NVRAM_LOG("Haman, serviceManager not ready");
        exit(1);
    }
    NVRAM_LOG("Haman, serviceManager work well");
}

int main()
{
    register_agent_service();
    ProcessState::self()->startThreadPool();
    NVRAM_LOG("NvRAMAgent Service is now ready");
    IPCThreadState::self()->joinThreadPool(true);
    return 0;
}
