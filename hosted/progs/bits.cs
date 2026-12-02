using System;

class Program
{
    // BitConverter writes through `fixed (byte* p = arr)` in its own IL, which in this
    // representation would write over a slot instead of four bytes -- so the conversions are
    // answered directly, and the width is the declaration's, never a guess from the value.
    static void Main()
    {
        Console.WriteLine(BitConverter.ToString(BitConverter.GetBytes(0x01020304)));
        Console.WriteLine(BitConverter.ToString(BitConverter.GetBytes(258L)));
        Console.WriteLine(BitConverter.ToString(BitConverter.GetBytes((short)-2)));
        Console.WriteLine(BitConverter.ToString(BitConverter.GetBytes(1.5f)));
        Console.WriteLine(BitConverter.ToString(BitConverter.GetBytes(1.5)));
        Console.WriteLine(BitConverter.ToString(BitConverter.GetBytes(true)));
        Console.WriteLine(BitConverter.ToString(BitConverter.GetBytes('A')));

        byte[] b = new byte[] { 4, 3, 2, 1 };
        Console.WriteLine(BitConverter.ToInt32(b, 0));
        Console.WriteLine(BitConverter.ToInt64(new byte[] { 8, 7, 6, 5, 4, 3, 2, 1 }, 0));
        Console.WriteLine(BitConverter.ToUInt16(new byte[] { 255, 255 }, 0));
        Console.WriteLine(BitConverter.ToInt16(new byte[] { 255, 255 }, 0));
        Console.WriteLine(BitConverter.ToDouble(new byte[] { 0, 0, 0, 0, 0, 0, 248, 63 }, 0));
        Console.WriteLine(BitConverter.ToSingle(new byte[] { 0, 0, 192, 63 }, 0));
        Console.WriteLine(BitConverter.IsLittleEndian);

        // round trip through bytes and back, the way a length-prefixed frame would
        int n = 123456;
        byte[] framed = BitConverter.GetBytes(n);
        Console.WriteLine(framed.Length + ":" + BitConverter.ToInt32(framed, 0));

        // a char[] initializer is a FieldRVA blob: its elements are two bytes wide, not slots
        char[] cs = new char[] { 'w', 'u', 'b', 'u' };
        Console.WriteLine(new string(cs));
        Console.WriteLine(cs.Length + ":" + cs[0] + "," + cs[3]);

        // Base64: the single-argument overloads, with the standard alphabet and no line breaks
        Console.WriteLine(Convert.ToBase64String(new byte[] { 1, 2, 250 }));
        Console.WriteLine(Convert.ToBase64String(new byte[] { 1, 2 }));
        Console.WriteLine(Convert.ToBase64String(new byte[0]));
        byte[] dec = Convert.FromBase64String("AQL6");
        Console.WriteLine(dec.Length + ":" + dec[0] + "," + dec[1] + "," + dec[2]);
        Console.WriteLine(Convert.FromBase64String(Convert.ToBase64String(BitConverter.GetBytes(4242))).Length);

        // Convert.ToString(value, toBase): two arguments, and the arity is shared with the
        // format-provider overload -- the declared type of the second argument is what decides.
        // Outside base 10 the value is read as unsigned, the BCL's own rule.
        Console.WriteLine(Convert.ToInt32("ff", 16));
        Console.WriteLine(Convert.ToInt32("1010", 2));
        Console.WriteLine(Convert.ToInt32("-42"));
        Console.WriteLine(Convert.ToString(255, 16));
        Console.WriteLine(Convert.ToString(255, 2));
        Console.WriteLine(Convert.ToString(-1, 16));
        Console.WriteLine(Convert.ToString(-1L, 16));
        Console.WriteLine(Convert.ToInt32("7fffffff", 16));
        Console.WriteLine(Convert.ToString(65535, 8) + " " + Convert.ToInt32("777", 8));
    }
}
