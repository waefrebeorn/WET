using System;
using System.Collections;
using System.Collections.Generic;

public class MyEnum : IEnumerator<int>, IDisposable
{
    private int[] a;
    private int i = -1;
    public static int Disposed;
    public MyEnum(int[] a) { this.a = a; }
    public int Current { get { return a[i]; } }
    object IEnumerator.Current { get { return Current; } }
    public bool MoveNext() { return ++i < a.Length; }
    public void Reset() { i = -1; }
    public void Dispose() { ++Disposed; }
}

public class MyColl : IEnumerable<int>
{
    public static int DisposedViaEnum;
    public IEnumerator<int> GetEnumerator() { return new MyEnum(new int[] { 5, 7 }); }
    IEnumerator IEnumerable.GetEnumerator() { return GetEnumerator(); }
}

public static class Program
{
    public static int Main()
    {
        dynamic c = new int[] { 5, 7 };
        int total = 0;
        foreach (var v in c) total += v;
        Console.WriteLine("total=" + total);

        dynamic d = new MyColl();
        int total2 = 0;
        foreach (var v in d) total2 += v;
        Console.WriteLine("total2=" + total2 + " disp=" + MyEnum.Disposed);
        Console.WriteLine("ok");
        return 0;
    }
}
