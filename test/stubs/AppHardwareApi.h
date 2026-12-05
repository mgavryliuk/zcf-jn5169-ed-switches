#ifndef APP_HARDWARE_API_STUB_H
#define APP_HARDWARE_API_STUB_H
#include <jendefs.h>
extern uint32 g_u32DioState;
void vAHI_DioSetDirection(uint32 u32Inputs, uint32 u32Outputs);
void vAHI_DioSetPullup(uint32 u32On, uint32 u32Off);
void vAHI_DioInterruptEdge(uint32 u32Rising, uint32 u32Falling);
void vAHI_DioInterruptEnable(uint32 u32Enable, uint32 u32Disable);
uint32 u32AHI_DioInterruptStatus(void);
uint32 u32AHI_DioReadInput(void);
#endif
