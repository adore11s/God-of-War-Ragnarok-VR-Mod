; Export stubs for the xinput1_4.dll proxy (GoWR imports XINPUT1_4.dll ordinals 2 and 3 statically). Each stub
; tail-jumps through a pointer that proxy.cpp fills from the real %SystemRoot%\System32\xinput1_4.dll, so the
; stubs are signature-agnostic and preserve every argument register and the stack exactly.

STUB MACRO name
    EXTERN g_real_&name:QWORD
    PUBLIC stub_&name
stub_&name PROC
    jmp QWORD PTR [g_real_&name]
stub_&name ENDP
ENDM

.code
STUB XInputGetState
STUB XInputSetState
STUB XInputGetCapabilities
STUB XInputEnable
STUB XInputGetBatteryInformation
STUB XInputGetKeystroke
STUB XInputGetAudioDeviceIds
STUB ord100
STUB ord101
STUB ord102
STUB ord103
STUB ord104
STUB ord108
STUB ord109
END
