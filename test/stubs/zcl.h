#ifndef ZCL_STUB_H
#define ZCL_STUB_H
#include <jendefs.h>
#include "zcl_options.h"
typedef enum { E_ZCL_SUCCESS = 0, E_ZCL_FAIL = 1 } teZCL_Status;
typedef struct { void *pvEndPointSharedStructPtr; } tsZCL_ClusterInstance;
typedef struct { void *pvEndPointSharedStructPtr; } tsZCL_ClusterDefinition;
typedef struct { int dummy; } tsZCL_CallBackEvent;
typedef struct { int dummy; } tsZCL_AttributeDefinition;
teZCL_Status eZCL_SearchForClusterEntry(uint8 u8Endpoint, uint16 u16ClusterId, bool bAuthenticated, tsZCL_ClusterInstance **psClusterInstance);
#endif
