// Type.GetEnumUnderlyingType() names the enum's `value__` storage exactly, and GetTypeCodeImpl is
// the runtime half of GetTypeCode. Both answer from the same metadata the interpreter already reads.
using System;

enum Bytes : byte { A = 1, B = 200 }
enum Longs : long { X = -5 }
enum Plain { P, Q }

class P {
    static void Main () {
        Console.WriteLine (typeof (Bytes).GetEnumUnderlyingType ());
        Console.WriteLine (typeof (Longs).GetEnumUnderlyingType ());
        Console.WriteLine (typeof (Plain).GetEnumUnderlyingType ());
    }
}
