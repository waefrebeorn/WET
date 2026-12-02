using System;

/* Narrow floating point, in arrays and beside R8 arithmetic. An initializer blob stores an R4 in
 * four bytes; reading it as eight gives a number that is not merely wrong but is not a float at
 * all. */
class FA
{
    static void Main()
    {
        float[] f = { 1.23F, 4.5F, 6.24F };
        Console.WriteLine(f[0]);
        Console.WriteLine(f[1]);
        Console.WriteLine(f[0] == 1.23F);
        Console.WriteLine(f.Length);

        double[] d = { 34.4567, 90.1226, 54.9823 };
        Console.WriteLine(d[1]);
        Console.WriteLine(d[1] == 90.1226);

        float sum = 0F;
        for (int i = 0; i < f.Length; i++) sum = sum + f[i];
        Console.WriteLine(sum);

        float x = 1.23F;
        float y = x * 2F;
        Console.WriteLine(y);
        Console.WriteLine(y > x);
        Console.WriteLine((int)y);

        /* a float element read out of a rank-2 array, and written back into it */
        float[,] g = new float[2, 2];
        g[1, 0] = 2.5F;
        Console.WriteLine(g[1, 0] + g[1, 0]);
    }
}
