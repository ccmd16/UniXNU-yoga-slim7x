/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef NULL
#undef NULL
#endif
#include "../tools/yoga-efi-input-proof.c"

typedef struct {
  EFI_USB_IO_PROTOCOL Usb;
  EFI_SIMPLE_POINTER_PROTOCOL Ptr;
  UINT16 Product;
  UINT8 Klass;
  UINTN Polls;
} MOCK;
static MOCK Handles[3];
static EFI_HANDLE UsbHandles[3], PointerHandles[1];
static UINTN Scenario, Releases, Stalls;

static EFI_STATUS EFIAPI Device(EFI_USB_IO_PROTOCOL *P, EFI_USB_DEVICE_DESCRIPTOR *D) {
  MOCK *H=(MOCK *)P;
  memset(D,0,sizeof(*D));
  D->Length=sizeof(*D);D->DescriptorType=1;D->IdVendor=0x35d6;D->IdProduct=H->Product;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Interface(EFI_USB_IO_PROTOCOL *P, EFI_USB_INTERFACE_DESCRIPTOR *D) {
  MOCK *H=(MOCK *)P;
  memset(D,0,sizeof(*D));
  D->Length=sizeof(*D);D->DescriptorType=4;D->InterfaceClass=H->Klass;
  D->InterfaceSubClass=1;D->InterfaceProtocol=2;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI State(EFI_SIMPLE_POINTER_PROTOCOL *P, EFI_SIMPLE_POINTER_STATE *S) {
  MOCK *H=(MOCK *)((UINT8 *)P-__builtin_offsetof(MOCK,Ptr));
  ++H->Polls;
  if(Scenario==2)return EFI_DEVICE_ERROR;
  if(H->Polls>3)return EFI_NOT_READY;
  S->RelativeMovementX=H->Polls==2?1:0;
  S->LeftButton=H->Polls==2;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Existing(EFI_HANDLE Handle, EFI_GUID *Guid, VOID **Out) {
  MOCK *H=Handle;
  if(!memcmp(Guid,&UsbGuid,sizeof(*Guid))) {*Out=&H->Usb;return EFI_SUCCESS;}
  if(!memcmp(Guid,&PointerGuid,sizeof(*Guid)) && H->Ptr.GetState) {*Out=&H->Ptr;return EFI_SUCCESS;}
  return EFI_UNSUPPORTED;
}
static EFI_STATUS EFIAPI Locate(EFI_LOCATE_SEARCH_TYPE Search, EFI_GUID *Guid, VOID *Key,
                               UINTN *Count, EFI_HANDLE **Found) {
  assert(Search==ByProtocol && !Key);
  if(!Scenario)return EFI_NOT_FOUND;
  if(!memcmp(Guid,&UsbGuid,sizeof(*Guid))) {*Count=3;*Found=UsbHandles;return EFI_SUCCESS;}
  if(!memcmp(Guid,&PointerGuid,sizeof(*Guid))) {*Count=1;*Found=PointerHandles;return EFI_SUCCESS;}
  assert(0);return EFI_UNSUPPORTED;
}
static EFI_STATUS EFIAPI Free(VOID *Buffer) {
  assert(Buffer==UsbHandles || Buffer==PointerHandles);
  ++Releases;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Stall(UINTN Us) {
  assert(Us==SAMPLE_US);
  ++Stalls;
  return EFI_SUCCESS;
}
int main(void) {
  EFI_BOOT_SERVICES Bs={0};
  Bs.LocateHandleBuffer=Locate;Bs.HandleProtocol=Existing;Bs.FreePool=Free;Bs.Stall=Stall;
  for(UINTN I=0;I<3;++I){
    Handles[I].Usb.UsbGetDeviceDescriptor=Device;Handles[I].Usb.UsbGetInterfaceDescriptor=Interface;
    UsbHandles[I]=&Handles[I];
  }
  Handles[0].Product=0x2510;Handles[0].Klass=9;Handles[1].Product=0x3510;Handles[1].Klass=9;
  Handles[2].Klass=3;Handles[2].Ptr.GetState=State;PointerHandles[0]=&Handles[2];
  INPUT_PROOF Proof={0};
  UsbCensus(&Bs,&Proof);PointerCensus(&Bs,&Proof);
  assert(!Releases && !Stalls);
  Scenario=1;UsbCensus(&Bs,&Proof);PointerCensus(&Bs,&Proof);
  assert(Proof.DockUsb2==1 && Proof.DockUsb3==1 && Proof.BootMouse==1 &&
         Proof.SameHandleUsbMouse==1 && Proof.PointerPackets==3 &&
         Proof.MovePackets==1 && Proof.ButtonPackets==2 && Proof.PointerErrors==0);
  assert(Releases==2 && Stalls==SAMPLE_MAX);
  Scenario=2;Proof=(INPUT_PROOF){0};Handles[2].Polls=0;
  PointerCensus(&Bs,&Proof);
  assert(Proof.PointerErrors==1 && Proof.PointerPackets==0 && Handles[2].Polls==1);
  puts("PASS: USB boot pointer observed through existing UEFI protocol, bounded absence/errors, no controller initialization");
}
