using System;
class X {
    static void Assert(object expected, object value) {
        if (expected == null && value == null) return;
        if (!expected.Equals(value))
            Console.WriteLine("ERROR {0} != {1}", expected, value);
    }
    static void Main() {
        decimal[] darray = { 0M, 1M, 2M, 1.1M, -2M };
        for (int i = 0; i < darray.Length; ++i) {
            decimal dv = darray[i];
            Console.WriteLine(i + ": " + dv + " | boxed: " + (object)dv);
        }
        for (decimal i = 0; i < darray.Length; ++i) Assert(i, darray[(int)i]);
        Console.WriteLine("done");
    }
}
