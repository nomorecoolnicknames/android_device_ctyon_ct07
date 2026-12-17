#include "NvRAMAgentClient.h"
#include "ct07_nvram_identity.h"

#include <android/log.h>
#include <stdlib.h>
#include <string.h>

#define NVRAM_LOG(...) __android_log_print(ANDROID_LOG_DEBUG, "NVRAM", __VA_ARGS__)

using namespace android;

class BpNvRAMAgent;

const String16 INvRAMAgent::descriptor("NvRAMAgent");

INvRAMAgent::INvRAMAgent()
{
}

INvRAMAgent::~INvRAMAgent()
{
}

const String16& INvRAMAgent::getInterfaceDescriptor() const
{
    return descriptor;
}


/*
 * The proxy.  The stock BpNvRAMAgent does not implement readFileByName or
 * writeFileByName: its two vtable slots return 0 and 1 without touching the
 * binder.  The two names are kept as no-ops here (except that an identity
 * write name is refused and logged), so a caller sees the stock answers and no
 * file is written by either.
 */
class BpNvRAMAgent : public android::BpInterface<INvRAMAgent> {
public:
    explicit BpNvRAMAgent(const sp<IBinder>& impl)
        : android::BpInterface<INvRAMAgent>(impl)
    {
    }

    virtual char* readFile(int file_lid, int* size)
    {
        Parcel data, reply;
        data.writeInterfaceToken(getInterfaceDescriptor());
        data.writeInt32(file_lid);
        remote()->transact(1, data, &reply);
        int32_t status = reply.readInt32();
        char* buf = NULL;
        if (status >= 0) {
            int32_t len = reply.readInt32();
            *size = len;
            if (len > 0) {
                buf = (char*)malloc((size_t)len);
                if (buf)
                    reply.read(buf, (size_t)len);
            }
        } else {
            NVRAM_LOG("Read Error,file_lid = %d\n", file_lid);
        }
        return buf;
    }

    virtual int writeFile(int file_lid, int size, char* buf)
    {
        if (nvram_agent_is_identity_lid(file_lid)) {
            NVRAM_LOG("refusing write to identity record lid=%d", file_lid);
            return 0;
        }
        Parcel data, reply;
        data.writeInterfaceToken(getInterfaceDescriptor());
        data.writeInt32(file_lid);
        data.writeInt32(size);
        data.write(buf, (size_t)size);
        remote()->transact(2, data, &reply);
        int32_t status = reply.readInt32();
        int32_t ret = 0;
        if (status >= 0) {
            ret = reply.readInt32();
        } else {
            NVRAM_LOG("writeFile Error,file_lid = %d\n", file_lid);
        }
        return ret;
    }

    virtual char* readFileByName(char* filename, int* size)
    {
        (void)filename;
        (void)size;
        return 0;
    }

    virtual int writeFileByName(char* filename, int size, char* buf)
    {
        (void)size;
        (void)buf;
        if (nvram_agent_is_identity_name(filename)) {
            NVRAM_LOG("refusing write to identity record name=%s",
                  filename ? filename : "(null)");
            return 0;
        }
        return 1;
    }

    virtual int getFileDesSize(int file_lid, int* size, int* rec_num)
    {
        Parcel data, reply;
        data.writeInterfaceToken(getInterfaceDescriptor());
        data.writeInt32(file_lid);
        remote()->transact(5, data, &reply);
        int32_t status = reply.readInt32();
        if (status >= 0) {
            *size = reply.readInt32();
            *rec_num = reply.readInt32();
            return 1;
        }
        NVRAM_LOG("getFileDesSize Error,file_lid = %d\n", file_lid);
        return 0;
    }

    virtual int writeFileEx(int file_lid, int rec_no, int size, char* buf)
    {
        if (nvram_agent_is_identity_lid(file_lid)) {
            NVRAM_LOG("refusing write to identity record lid=%d", file_lid);
            return 0;
        }
        Parcel data, reply;
        data.writeInterfaceToken(getInterfaceDescriptor());
        data.writeInt32(file_lid);
        data.writeInt32(rec_no);
        data.writeInt32(size);
        data.write(buf, (size_t)size);
        remote()->transact(6, data, &reply);
        int32_t status = reply.readInt32();
        int32_t ret = 0;
        if (status >= 0) {
            ret = reply.readInt32();
        } else {
            NVRAM_LOG("writeFile Error,file_lid = %d\n", file_lid);
        }
        return ret;
    }
};

sp<INvRAMAgent> INvRAMAgent::asInterface(const sp<IBinder>& obj)
{
    sp<INvRAMAgent> intr;
    if (obj != NULL) {
        intr = static_cast<INvRAMAgent*>(
            obj->queryLocalInterface(INvRAMAgent::descriptor).get());
        if (intr == NULL) {
            intr = new BpNvRAMAgent(obj);
        }
    }
    return intr;
}

/* Emit the weak vtables and sp<> destructors the stock library exports (the
 * ABI the factory libs were linked against).  The C1 alias keeps the complete
 * constructor symbol: INvRAMAgent is abstract, so only the base-object C2 is
 * ever called by C++ code, but the old toolchain emitted C1 as well. */
template class android::BpInterface<INvRAMAgent>;
template class android::sp<android::IBinder>;
template class android::sp<INvRAMAgent>;
__asm__(".globl _ZN11INvRAMAgentC1Ev\n"
        ".type _ZN11INvRAMAgentC1Ev,%function\n"
        ".set _ZN11INvRAMAgentC1Ev, _ZN11INvRAMAgentC2Ev\n");
