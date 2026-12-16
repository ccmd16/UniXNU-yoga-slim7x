/* SPDX-License-Identifier: MIT */
/*
 * Read existing UEFI USB device/interface descriptors and Simple Pointer
 * state. This is a diagnostic EFI application, not a loader or a macOS
 * driver. Never connect/disconnect a controller or reset any protocol.
 */
#include <Uefi.h>
#include <Protocol/SimplePointer.h>
#include <Protocol/UsbIo.h>

#define SCAN_MAX_USB 256u
#define SCAN_MAX_POINTER 32u
#define SAMPLE_MAX 250u
#define SAMPLE_US 20000u

static EFI_GUID UsbGuid = EFI_USB_IO_PROTOCOL_GUID;
static EFI_GUID PointerGuid = EFI_SIMPLE_POINTER_PROTOCOL_GUID;

typedef struct {
  UINTN UsbHandles;
  UINTN DescriptorPairs;
  UINTN DockUsb2;
  UINTN DockUsb3;
  UINTN BootKeyboard;
  UINTN BootMouse;
  UINTN PointerHandles;
  UINTN SameHandleUsbMouse;
  UINTN PointerPackets;
  UINTN MovePackets;
  UINTN ButtonPackets;
  UINTN PointerErrors;
  UINTN UsbCapped;
  UINTN PointerCapped;
} INPUT_PROOF;

static BOOLEAN
OpenExisting(EFI_BOOT_SERVICES *Bs, EFI_HANDLE Handle, EFI_GUID *Guid, VOID **Protocol)
{
  *Protocol = NULL;
  return !EFI_ERROR(Bs->HandleProtocol(Handle, Guid, Protocol)) && *Protocol != NULL;
}

static BOOLEAN
ReadUsb(EFI_BOOT_SERVICES *Bs, EFI_HANDLE Handle, EFI_USB_DEVICE_DESCRIPTOR *Dev,
        EFI_USB_INTERFACE_DESCRIPTOR *Intf)
{
  EFI_USB_IO_PROTOCOL *Usb = NULL;
  if (!OpenExisting(Bs, Handle, &UsbGuid, (VOID **)&Usb) ||
      !Usb->UsbGetDeviceDescriptor || !Usb->UsbGetInterfaceDescriptor ||
      EFI_ERROR(Usb->UsbGetDeviceDescriptor(Usb, Dev)) ||
      Dev->Length < sizeof(*Dev) || Dev->DescriptorType != 1 ||
      EFI_ERROR(Usb->UsbGetInterfaceDescriptor(Usb, Intf)) ||
      Intf->Length < sizeof(*Intf) || Intf->DescriptorType != 4) {
    return FALSE;
  }
  return TRUE;
}

static BOOLEAN
IsBootMouse(const EFI_USB_INTERFACE_DESCRIPTOR *Intf)
{
  return Intf->InterfaceClass == 3 && Intf->InterfaceSubClass == 1 &&
         Intf->InterfaceProtocol == 2;
}

static VOID
UsbCensus(EFI_BOOT_SERVICES *Bs, INPUT_PROOF *Out)
{
  EFI_HANDLE *Buffer = NULL;
  UINTN Count = 0;
  if (EFI_ERROR(Bs->LocateHandleBuffer(ByProtocol, &UsbGuid, NULL, &Count, &Buffer)) ||
      !Buffer) {
    return;
  }

  Out->UsbHandles = Count;
  if (Count > SCAN_MAX_USB) {
    Count = SCAN_MAX_USB;
    Out->UsbCapped = 1;
  }

  for (UINTN I = 0; I < Count; ++I) {
    EFI_USB_DEVICE_DESCRIPTOR Dev;
    EFI_USB_INTERFACE_DESCRIPTOR Intf;
    if (!ReadUsb(Bs, Buffer[I], &Dev, &Intf)) {
      continue;
    }
    ++Out->DescriptorPairs;
    if (Intf.InterfaceClass == 9 && Dev.IdVendor == 0x35d6) {
      if (Dev.IdProduct == 0x2510) ++Out->DockUsb2;
      if (Dev.IdProduct == 0x3510) ++Out->DockUsb3;
    }
    if (IsBootMouse(&Intf)) ++Out->BootMouse;
    if (Intf.InterfaceClass == 3 && Intf.InterfaceSubClass == 1 &&
        Intf.InterfaceProtocol == 1) ++Out->BootKeyboard;
  }
  Bs->FreePool(Buffer);
}

static VOID
PointerCensus(EFI_BOOT_SERVICES *Bs, INPUT_PROOF *Out)
{
  EFI_HANDLE *Buffer = NULL;
  UINTN Count = 0;
  if (EFI_ERROR(Bs->LocateHandleBuffer(ByProtocol, &PointerGuid, NULL, &Count, &Buffer)) ||
      !Buffer) {
    return;
  }
  Out->PointerHandles = Count;
  if (Count > SCAN_MAX_POINTER) {
    Count = SCAN_MAX_POINTER;
    Out->PointerCapped = 1;
  }

  EFI_SIMPLE_POINTER_PROTOCOL *Pointer[SCAN_MAX_POINTER];
  BOOLEAN LastLeft[SCAN_MAX_POINTER];
  BOOLEAN LastRight[SCAN_MAX_POINTER];
  UINTN Active = 0;
  for (UINTN I = 0; I < Count; ++I) {
    EFI_SIMPLE_POINTER_PROTOCOL *P = NULL;
    if (OpenExisting(Bs, Buffer[I], &PointerGuid, (VOID **)&P) && P->GetState) {
      Pointer[Active] = P;
      LastLeft[Active] = FALSE;
      LastRight[Active] = FALSE;
      ++Active;
      EFI_USB_DEVICE_DESCRIPTOR Dev;
      EFI_USB_INTERFACE_DESCRIPTOR Intf;
      if (ReadUsb(Bs, Buffer[I], &Dev, &Intf) && IsBootMouse(&Intf)) {
        ++Out->SameHandleUsbMouse;
      }
    }
  }
  for (UINTN Tick = 0; Active && Tick < SAMPLE_MAX; ++Tick) {
    for (UINTN I = 0; I < Active; ++I) {
      EFI_SIMPLE_POINTER_STATE State = {0};
      if (!Pointer[I]) continue;
      EFI_STATUS Result = Pointer[I]->GetState(Pointer[I], &State);
      if (Result == EFI_NOT_READY) continue;
      if (EFI_ERROR(Result)) {
        ++Out->PointerErrors;
        Pointer[I] = NULL;
        continue;
      }
      ++Out->PointerPackets;
      if (State.RelativeMovementX || State.RelativeMovementY || State.RelativeMovementZ) {
        ++Out->MovePackets;
      }
      if ((State.LeftButton != LastLeft[I]) || (State.RightButton != LastRight[I])) {
        ++Out->ButtonPackets;
        LastLeft[I] = State.LeftButton;
        LastRight[I] = State.RightButton;
      }
    }
    Bs->Stall(SAMPLE_US);
  }
  Bs->FreePool(Buffer);
}

static VOID
PrintResult(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *Output, CHAR16 *Label, UINTN Number)
{
  CHAR16 Reversed[24], Line[27];
  UINTN Digits = 0, Used = 0;
  do {
    Reversed[Digits++] = (CHAR16)(L'0' + Number % 10);
    Number /= 10;
  } while (Number != 0);
  while (Digits) Line[Used++] = Reversed[--Digits];
  Line[Used++] = L'\r';
  Line[Used++] = L'\n';
  Line[Used] = 0;
  Output->OutputString(Output, Label);
  Output->OutputString(Output, Line);
}

EFI_STATUS EFIAPI
UefiMain(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  (VOID)ImageHandle;
  if (!SystemTable || !SystemTable->BootServices || !SystemTable->ConOut ||
      !SystemTable->ConOut->OutputString || !SystemTable->BootServices->Stall ||
      !SystemTable->BootServices->LocateHandleBuffer || !SystemTable->BootServices->HandleProtocol ||
      !SystemTable->BootServices->FreePool) {
    return EFI_UNSUPPORTED;
  }
  EFI_BOOT_SERVICES *Bs = SystemTable->BootServices;
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *Output = SystemTable->ConOut;
  INPUT_PROOF Proof = {0};

  Output->OutputString(Output, L"Yoga firmware pointer proof; move/click for five seconds.\r\n");
  UsbCensus(Bs, &Proof);
  PointerCensus(Bs, &Proof);
  PrintResult(Output, L"USB firmware handles: ", Proof.UsbHandles);
  PrintResult(Output, L"Read device + interface: ", Proof.DescriptorPairs);
  PrintResult(Output, L"Dock USB2 interfaces: ", Proof.DockUsb2);
  PrintResult(Output, L"Dock USB3 interfaces: ", Proof.DockUsb3);
  PrintResult(Output, L"USB boot keyboard interfaces: ", Proof.BootKeyboard);
  PrintResult(Output, L"USB boot mouse interfaces: ", Proof.BootMouse);
  PrintResult(Output, L"Simple Pointer handles: ", Proof.PointerHandles);
  PrintResult(Output, L"USB boot mouse on same handle: ", Proof.SameHandleUsbMouse);
  PrintResult(Output, L"Pointer packets: ", Proof.PointerPackets);
  PrintResult(Output, L"Move: ", Proof.MovePackets);
  PrintResult(Output, L"Button transitions: ", Proof.ButtonPackets);
  PrintResult(Output, L"Retired bad pointer handles: ", Proof.PointerErrors);
  PrintResult(Output, L"USB / Pointer enumeration truncated: ", Proof.UsbCapped || Proof.PointerCapped);
  Output->OutputString(Output, L"UEFI only: this does not enable macOS input.\r\n");

  /* Allow the user to photograph the aggregate output without reading any keys. */
  Bs->Stall(3000000u);
  return EFI_SUCCESS;
}
