/* Ground truth for ARRAY cast compatibility, measured on the reference desktop CLR
 * (C:/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe and its runtime).
 * Build: csc /nologo /o tools/probe-array-casts.cs && ./tools/probe-array-casts.exe
 * Kept as the oracle for the interpreter's isinst/castclass on arrays. */
using System; using System.Collections; using System.Collections.Generic;
class P {
  static void T(string n, bool b) { Console.WriteLine(n.PadRight(34) + " = " + (b ? "true" : "false")); }
  static void Main() {
    object bo=new bool[1], by=new byte[1], sb=new sbyte[1], i2=new short[1], u2=new ushort[1],
           ch=new char[1], i4=new int[1], u4=new uint[1], l8=new long[1], u8=new ulong[1],
           r4=new float[1], r8=new double[1], ip=new IntPtr[1], up=new UIntPtr[1],
           st=new string[1], ob=new object[1], dw=new DayOfWeek[1], dt=new DateTime[1],
           m2=new int[1,1];

    T("bool[] is byte[]", bo is byte[]);
    T("sbyte[] is byte[]", sb is byte[]);
    T("short[] is ushort[]", i2 is ushort[]);
    T("int[] is uint[]", i4 is uint[]);
    T("long[] is ulong[]", l8 is ulong[]);
    T("IntPtr[] is UIntPtr[]", ip is UIntPtr[]);
    T("IntPtr[] is long[]", ip is long[]);
    T("int[] is short[]", i4 is short[]);
    T("char[] is ushort[]", ch is ushort[]);
    T("float[] is double[]", r4 is double[]);
    T("DayOfWeek[] is int[]", dw is int[]);
    T("DayOfWeek[] is IList<int>", dw is IList<int>);
    T("DayOfWeek[] is IList<DayOfWeek>", dw is IList<DayOfWeek>);

    T("int[] is IList<uint>", i4 is IList<uint>);
    T("uint[] is IList<int>", u4 is IList<int>);
    T("int[] is IList<int>", i4 is IList<int>);
    T("bool[] is IList<bool>", bo is IList<bool>);
    T("bool[] is IList<byte>", bo is IList<byte>);
    T("int[] is IList", i4 is IList);
    T("int[] is ICollection", i4 is ICollection);
    T("int[] is IEnumerable", i4 is IEnumerable);
    T("int[] is Array", i4 is Array);
    T("int[] is ICloneable", i4 is ICloneable);
    T("int[] is IStructuralEquatable", i4 is IStructuralEquatable);
    T("int[] is IEnumerable<int>", i4 is IEnumerable<int>);
    T("int[] is IReadOnlyList<int>", i4 is IReadOnlyList<int>);
    T("int[] is ICollection<object>", i4 is ICollection<object>);
    T("int[] is IList<ValueType>", i4 is IList<ValueType>);

    T("string[] is object[]", st is object[]);
    T("object[] is string[]", ob is string[]);
    T("string[] is IList<object>", st is IList<object>);
    T("string[] is IEnumerable<string>", st is IEnumerable<string>);

    T("int[,] is Array", m2 is Array);
    T("int[,] is IList", m2 is IList);
    T("int[,] is IEnumerable<int>", m2 is IEnumerable<int>);
    T("int[,] is IList<int>", m2 is IList<int>);
  }
}