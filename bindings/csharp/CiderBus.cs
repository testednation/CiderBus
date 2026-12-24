// CiderBus C# / .NET P/Invoke binding for idevice_driver.dll

using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace CiderBus
{
    public enum DeviceMode : int
    {
        Unknown  = 0,
        Normal   = 1,
        Recovery = 2,
        Dfu      = 3,
        Wtf      = 4
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Ansi)]
    public struct SerialMeta
    {
        public ushort Cpid;
        public byte Cprv, Cpfm, Scep, Bdid;
        public ulong Ecid;
        public byte Ibfl;
        public int HasCpid;
        public int HasEcid;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)]  public string Srtg;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)]  public string Srnm;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string Nonc;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)]  public string Udid;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Ansi)]
    public struct DeviceInfo
    {
        public uint DeviceId;
        public ushort VendorId;
        public ushort ProductId;
        public ushort BcdDevice;
        public byte BusNumber;
        public byte DeviceAddress;
        public DeviceMode Mode;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)] public string Serial;
        public SerialMeta Meta;
    }

    public sealed class CiderBusContext : IDisposable
    {
        private const string DllName = "idevice_driver.dll";
        private IntPtr _ctx;

        [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
        private static extern int idevice_context_create(out IntPtr ctx);

        [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
        private static extern void idevice_context_destroy(IntPtr ctx);

        [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
        private static extern int idevice_enumerate(IntPtr ctx, out IntPtr list, out UIntPtr count);

        [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
        private static extern void idevice_free_list(IntPtr list);

        [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
        private static extern IntPtr idevice_status_str(int status);

        public CiderBusContext()
        {
            int rc = idevice_context_create(out _ctx);
            if (rc != 0 || _ctx == IntPtr.Zero)
                throw new InvalidOperationException($"idevice_context_create failed: {StatusString(rc)}");
        }

        public static string StatusString(int code) =>
            Marshal.PtrToStringAnsi(idevice_status_str(code)) ?? "Unknown";

        public IReadOnlyList<DeviceInfo> Enumerate()
        {
            int rc = idevice_enumerate(_ctx, out IntPtr listPtr, out UIntPtr count);
            if (rc != 0)
                throw new InvalidOperationException($"idevice_enumerate failed: {StatusString(rc)}");

            var results = new List<DeviceInfo>();
            try
            {
                int n = checked((int)count.ToUInt64());
                int stride = Marshal.SizeOf<DeviceInfo>();
                for (int i = 0; i < n; i++)
                {
                    IntPtr elem = IntPtr.Add(listPtr, i * stride);
                    results.Add(Marshal.PtrToStructure<DeviceInfo>(elem));
                }
            }
            finally
            {
                if (listPtr != IntPtr.Zero)
                    idevice_free_list(listPtr);
            }
            return results;
        }

        public void Dispose()
        {
            if (_ctx != IntPtr.Zero)
            {
                idevice_context_destroy(_ctx);
                _ctx = IntPtr.Zero;
            }
        }
    }
}
