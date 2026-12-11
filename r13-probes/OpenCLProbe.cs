// SPDX-License-Identifier: MIT
// Direct native clvk probe: no OpenCL registry or system loader changes.
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class R13CL {
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr LoadLibraryEx(string path, IntPtr file, uint flags);
    [DllImport("kernel32.dll", CharSet=CharSet.Ansi, ExactSpelling=true)]
    static extern IntPtr GetProcAddress(IntPtr module, string name);
    static IntPtr module;
    static T F<T>(string name) {
        IntPtr p=GetProcAddress(module,name);
        if(p==IntPtr.Zero) throw new Exception("Missing export "+name);
        return (T)(object)Marshal.GetDelegateForFunctionPointer(p,typeof(T));
    }
    static void Check(int r,string step) {
        Console.WriteLine(step+"="+r);
        if(r!=0) throw new Exception(step+" failed: "+r);
    }
    static UIntPtr N(int n) { return new UIntPtr((uint)n); }
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Platforms(uint n,[Out] IntPtr[] p,out uint count);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Devices(IntPtr p,ulong t,uint n,[Out] IntPtr[] d,out uint count);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Info(IntPtr d,uint param,UIntPtr size,[Out] byte[] value,out UIntPtr used);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate IntPtr Context(IntPtr props,uint n,IntPtr[] d,IntPtr callback,IntPtr user,out int err);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate IntPtr Queue(IntPtr c,IntPtr d,ulong props,out int err);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate IntPtr Buffer(IntPtr c,ulong flags,UIntPtr size,IntPtr host,out int err);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate IntPtr ProgramSource(IntPtr c,uint n,IntPtr[] text,UIntPtr[] lengths,out int err);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Build(IntPtr p,uint n,IntPtr[] d,IntPtr opts,IntPtr notify,IntPtr user);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int BuildInfo(IntPtr p,IntPtr d,uint param,UIntPtr size,[Out] byte[] data,out UIntPtr used);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate IntPtr Kernel(IntPtr p,[MarshalAs(UnmanagedType.LPStr)] string name,out int err);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Arg(IntPtr k,uint i,UIntPtr size,ref IntPtr value);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Dispatch(IntPtr q,IntPtr k,uint dim,IntPtr offset,UIntPtr[] global,IntPtr local,uint num,IntPtr wait,IntPtr evt);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Read(IntPtr q,IntPtr b,uint blocking,UIntPtr offset,UIntPtr size,IntPtr dst,uint n,IntPtr wait,IntPtr evt);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Release(IntPtr p);
    static string Name(IntPtr d,uint param) {
        UIntPtr len; var f=F<Info>("clGetDeviceInfo");
        Check(f(d,param,UIntPtr.Zero,null,out len),"device info size");
        if(len.ToUInt64()>65536) throw new Exception("Invalid info size");
        byte[] a=new byte[(int)len.ToUInt64()];
        Check(f(d,param,len,a,out len),"device info");
        return Encoding.UTF8.GetString(a).TrimEnd('\0');
    }
    public static void Run(string path) {
        module=LoadLibraryEx(path,IntPtr.Zero,0x900);
        if(module==IntPtr.Zero) throw new Exception("LoadLibraryEx error "+Marshal.GetLastWin32Error());
        var platforms=F<Platforms>("clGetPlatformIDs");
        var devices=F<Devices>("clGetDeviceIDs");
        uint n; Check(platforms(0,null,out n),"clGetPlatformIDs");
        Console.WriteLine("PLATFORMS="+n);
        if(n==0 || n>64) throw new Exception("Invalid platform count");
        IntPtr[] ps=new IntPtr[n]; Check(platforms(n,ps,out n),"platform list");
        IntPtr device=IntPtr.Zero;
        foreach(IntPtr p in ps) {
            uint count; int result=devices(p,4,0,null,out count); // CL_DEVICE_TYPE_GPU only
            Console.WriteLine("GPU enumeration="+result+" count="+count);
            if(result!=0 || count==0 || count>64) continue;
            IntPtr[] ds=new IntPtr[count]; Check(devices(p,4,count,ds,out count),"GPU list");
            foreach(IntPtr d in ds) {
                string name=Name(d,0x102B); string vendor=Name(d,0x102C);
                Console.WriteLine("GPU="+name+" VENDOR="+vendor);
                if(device==IntPtr.Zero && name.IndexOf("Adreno",StringComparison.OrdinalIgnoreCase)>=0 && name.IndexOf("830",StringComparison.OrdinalIgnoreCase)>=0) device=d;
            }
        }
        if(device==IntPtr.Zero) throw new Exception("No Adreno 830 GPU; reject CPU/software fallback");
        IntPtr[] selected={device}; int e;
        IntPtr c=IntPtr.Zero,q=IntPtr.Zero,b=IntPtr.Zero,pgr=IntPtr.Zero,k=IntPtr.Zero,host=IntPtr.Zero,src=IntPtr.Zero;
        try {
            c=F<Context>("clCreateContext")(IntPtr.Zero,1,selected,IntPtr.Zero,IntPtr.Zero,out e); Check(e,"context");
            q=F<Queue>("clCreateCommandQueue")(c,device,0,out e); Check(e,"queue");
            const int count=256; int[] values=new int[count];
            for(int i=0;i<count;i++) values[i]=i*3;
            host=Marshal.AllocHGlobal(count*4); Marshal.Copy(values,0,host,count);
            b=F<Buffer>("clCreateBuffer")(c,33,N(count*4),host,out e); Check(e,"buffer");
            string source="__kernel void add7(__global int* data){size_t i=get_global_id(0);data[i]+=7;}";
            src=Marshal.StringToHGlobalAnsi(source);
            pgr=F<ProgramSource>("clCreateProgramWithSource")(c,1,new IntPtr[]{src},new UIntPtr[]{N(source.Length)},out e); Check(e,"program");
            int build=F<Build>("clBuildProgram")(pgr,1,selected,IntPtr.Zero,IntPtr.Zero,IntPtr.Zero);
            UIntPtr len;
            var log=F<BuildInfo>("clGetProgramBuildInfo");
            if(log(pgr,device,0x1183,UIntPtr.Zero,null,out len)==0 && len.ToUInt64()>0 && len.ToUInt64()<1048576) {
                byte[] data=new byte[(int)len.ToUInt64()];
                if(log(pgr,device,0x1183,len,data,out len)==0) Console.WriteLine("BUILD LOG: "+Encoding.UTF8.GetString(data).TrimEnd('\0'));
            }
            Check(build,"build");
            k=F<Kernel>("clCreateKernel")(pgr,"add7",out e); Check(e,"kernel");
            Check(F<Arg>("clSetKernelArg")(k,0,N(IntPtr.Size),ref b),"kernel arg");
            Check(F<Dispatch>("clEnqueueNDRangeKernel")(q,k,1,IntPtr.Zero,new UIntPtr[]{N(count)},IntPtr.Zero,0,IntPtr.Zero,IntPtr.Zero),"dispatch");
            Check(F<Read>("clEnqueueReadBuffer")(q,b,1,UIntPtr.Zero,N(count*4),host,0,IntPtr.Zero,IntPtr.Zero),"readback");
            Marshal.Copy(host,values,0,count);
            for(int i=0;i<count;i++) if(values[i]!=i*3+7) throw new Exception("Wrong result at "+i+": "+values[i]);
            Console.WriteLine("OPENCL_GPU_COMPUTE_PASS 256/256 values");
        } finally {
            if(k!=IntPtr.Zero) F<Release>("clReleaseKernel")(k);
            if(pgr!=IntPtr.Zero) F<Release>("clReleaseProgram")(pgr);
            if(b!=IntPtr.Zero) F<Release>("clReleaseMemObject")(b);
            if(q!=IntPtr.Zero) F<Release>("clReleaseCommandQueue")(q);
            if(c!=IntPtr.Zero) F<Release>("clReleaseContext")(c);
            if(host!=IntPtr.Zero) Marshal.FreeHGlobal(host);
            if(src!=IntPtr.Zero) Marshal.FreeHGlobal(src);
        }
    }
}
