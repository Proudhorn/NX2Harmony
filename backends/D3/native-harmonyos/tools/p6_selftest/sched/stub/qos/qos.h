/* host stand-in for the OHOS SDK's <qos/qos.h> (the enum values of the SDK header) */
#pragma once
typedef enum { QOS_BACKGROUND = 0, QOS_UTILITY, QOS_DEFAULT, QOS_USER_INITIATED, QOS_DEADLINE_REQUEST, QOS_USER_INTERACTIVE } QoS_Level;
int OH_QoS_SetThreadQoS(QoS_Level level);
int OH_QoS_GetThreadQoS(QoS_Level *level);
