#pragma once
/* What fault_forms.S loads before an access and stores after it. */
#define FAULT_FORMS_RAX 0
#define FAULT_FORMS_RBX 8
#define FAULT_FORMS_RCX 16
#define FAULT_FORMS_RDX 24
#define FAULT_FORMS_R8 32
#define FAULT_FORMS_R9 40
#define FAULT_FORMS_FLAGS 48
#define FAULT_FORMS_STACK 56
#define FAULT_FORMS_DONE 64
#define FAULT_FORMS_XMM9 80
#define FAULT_FORMS_YMM0 96
#define FAULT_FORMS_YMM1 128
#define FAULT_FORMS_RED_ZONE 0x45678901

#define FAULT_FORM_GOES_ON 0
#define FAULT_FORM_ENDS 1
