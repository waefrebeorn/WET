using System;
using System.Collections.Generic;

public class Program
{
    static void Try(string label, object o, Func<object, bool> can)
    {
        Console.WriteLine(label + "=" + can(o));
    }

    public static int Main()
    {
        object iarr = new int[] { 5 };
        object barr = new byte[] { 5 };
        object carr = new char[] { 'a' };
        object farr = new float[] { 1f };
        object oarr = new object[] { null };
        object sarr = new string[] { "x" };

        Console.WriteLine("int->IList<uint> " + (iarr is IList<uint>));
        Console.WriteLine("int->IList<long> " + (iarr is IList<long>));
        Console.WriteLine("int->IList<int> " + (iarr is IList<int>));
        Console.WriteLine("int->ICollection<short> " + (iarr is ICollection<short>));
        Console.WriteLine("byte->IList<sbyte> " + (barr is IList<sbyte>));
        Console.WriteLine("byte->IList<short> " + (barr is IList<short>));
        Console.WriteLine("char->IList<ushort> " + (carr is IList<ushort>));
        Console.WriteLine("float->IList<uint> " + (farr is IList<uint>));
        Console.WriteLine("float->IList<double> " + (farr is IList<double>));
        Console.WriteLine("obj[]->IList<string> " + (oarr is IList<string>));
        Console.WriteLine("obj[]->IList<object> " + (oarr is IList<object>));
        Console.WriteLine("string[]->IList<object> " + (sarr is IList<object>));
        Console.WriteLine("string[]->IList<string> " + (sarr is IList<string>));
        try { object x = (IList<uint>)iarr; Console.WriteLine("cast int->IList<uint> ok " + x.GetType().Name); }
        catch (Exception e) { Console.WriteLine("cast int->IList<uint> " + e.GetType().Name); }
        try { object x = (IList<long>)iarr; Console.WriteLine("cast int->IList<long> ok"); }
        catch (Exception e) { Console.WriteLine("cast int->IList<long> " + e.GetType().Name); }
        return 0;
    }
}
