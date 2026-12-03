// Type.HasElementType: true for arrays, byrefs and pointers. This runtime makes handles for arrays
// only, so an array and a plain type are the two answers that can occur.
using System;

class P {
    static void Main () {
        Console.WriteLine (typeof (int[]).HasElementType);
        Console.WriteLine (typeof (string[]).HasElementType);
        Console.WriteLine (typeof (int).HasElementType);
        Console.WriteLine (typeof (string).HasElementType);
        Type t = typeof (int[]);
        Console.WriteLine (t.IsArray + "|" + t.HasElementType);
    }
}
