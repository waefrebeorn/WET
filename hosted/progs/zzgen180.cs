using System;
using System.Runtime.InteropServices;

[StructLayout(LayoutKind.Explicit)]
public unsafe struct Value
{
    [FieldOffset(0)] public void* p;
    [FieldOffset(0)] public double n;
    [FieldOffset(0)] public long i;
    [FieldOffset(0)] public bool b;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct TValue
{
    public Value value;
    public TValue(long x)
    {
        value = new Value();
        value.i = x;
    }
    public override string ToString() { return value.i.ToString(); }
}

public class Program
{
    public static int Main()
    {
        TValue t = new TValue(1000L);
        Console.WriteLine("t=" + t);
        TValue[] values = new TValue[3];
        values[1] = new TValue(1000L);
        values[2] = new TValue(1L);
        Console.WriteLine("v1=" + values[1] + " v2=" + values[2]);
        return 0;
    }
}
