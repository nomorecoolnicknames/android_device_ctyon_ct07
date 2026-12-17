#ifndef CT07_NVRAM_AGENT_SERVER_H
#define CT07_NVRAM_AGENT_SERVER_H

#include "NvRAMAgentClient.h"

class NvRAMAgent : public android::BnInterface<INvRAMAgent> {
public:
    NvRAMAgent();
    virtual ~NvRAMAgent();

    virtual char* readFile(int file_lid, int* size);
    virtual int writeFile(int file_lid, int size, char* buf);
    virtual char* readFileByName(char* filename, int* size);
    virtual int writeFileByName(char* filename, int size, char* buf);
    virtual int getFileDesSize(int file_lid, int* size, int* rec_num);
    virtual int writeFileEx(int file_lid, int rec_no, int size, char* buf);

    virtual android::status_t onTransact(uint32_t code,
                                         const android::Parcel& data,
                                         android::Parcel* reply,
                                         uint32_t flags = 0);
};

#endif /* CT07_NVRAM_AGENT_SERVER_H */
