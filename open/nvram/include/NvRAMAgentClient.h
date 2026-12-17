#ifndef CT07_NVRAM_AGENT_CLIENT_H
#define CT07_NVRAM_AGENT_CLIENT_H

#include <binder/IInterface.h>
#include <binder/Binder.h>
#include <binder/Parcel.h>
#include <pthread.h>
#include <utils/String16.h>

#include "nvram.h"

class INvRAMAgent : public android::IInterface {
public:
    static const android::String16 descriptor;
    static android::sp<INvRAMAgent> asInterface(
        const android::sp<android::IBinder>& obj);
    virtual const android::String16& getInterfaceDescriptor() const;
    INvRAMAgent();
    virtual ~INvRAMAgent();

    virtual char* readFile(int file_lid, int* size) = 0;
    virtual int writeFile(int file_lid, int size, char* buf) = 0;
    virtual char* readFileByName(char* filename, int* size) = 0;
    virtual int writeFileByName(char* filename, int size, char* buf) = 0;
    virtual int getFileDesSize(int file_lid, int* size, int* rec_num) = 0;
    virtual int writeFileEx(int file_lid, int rec_no, int size, char* buf) = 0;
};

class NvRAMAgentClient {
public:
    NvRAMAgentClient();
    ~NvRAMAgentClient();

    static NvRAMAgentClient* create();

    char* readFile(int file_lid, int& size);
    int writeFile(int file_lid, int size, char* buf);
    int writeFileEx(int file_lid, int rec_no, int size, char* buf);
    char* readFileByName(char* filename, int& size);
    int writeFileByName(char* filename, int size, char* buf);
    int getFileDesSize(int file_lid, int& size, int& rec_num);

private:
    class DeathNotifier : public android::IBinder::DeathRecipient {
    public:
        DeathNotifier();
        virtual ~DeathNotifier();
        virtual void binderDied(const android::wp<android::IBinder>& who);
    };

    static android::sp<INvRAMAgent>& getNvRAMAgentService();
    static android::sp<INvRAMAgent> sNvRAMAgentService;
    static pthread_mutex_t sMutex;
    static android::sp<DeathNotifier> sDeathNotifier;
};

#endif /* CT07_NVRAM_AGENT_CLIENT_H */
