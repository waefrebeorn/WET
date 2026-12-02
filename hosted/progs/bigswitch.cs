using System;

/* A switch over every byte value.
 *
 * The jump table is bigger than one byte: `switch (b)` with cases 0..255 is 1 + 4 + 256*4 = 1029
 * bytes of instruction, and the decoder's instruction SIZE was a uint8_t, so it wrapped to 5. The
 * next instruction was then read from the middle of the table and the table itself was looked for
 * 1024 bytes too early -- a wild read, which is how this program used to end with no output at all
 * and no error. */
class BigSwitch
{
    static int Table(byte b)
    {
        switch (b)
        {
            case 0: return 1000; case 1: return 1001; case 2: return 1002; case 3: return 1003;
            case 4: return 1004; case 5: return 1005; case 6: return 1006; case 7: return 1007;
            case 8: return 1008; case 9: return 1009; case 10: return 1010; case 11: return 1011;
            case 12: return 1012; case 13: return 1013; case 14: return 1014; case 15: return 1015;
            case 16: return 1016; case 17: return 1017; case 18: return 1018; case 19: return 1019;
            case 20: return 1020; case 21: return 1021; case 22: return 1022; case 23: return 1023;
            case 24: return 1024; case 25: return 1025; case 26: return 1026; case 27: return 1027;
            case 28: return 1028; case 29: return 1029; case 30: return 1030; case 31: return 1031;
            case 32: return 1032; case 33: return 1033; case 34: return 1034; case 35: return 1035;
            case 36: return 1036; case 37: return 1037; case 38: return 1038; case 39: return 1039;
            case 40: return 1040; case 41: return 1041; case 42: return 1042; case 43: return 1043;
            case 44: return 1044; case 45: return 1045; case 46: return 1046; case 47: return 1047;
            case 48: return 1048; case 49: return 1049; case 50: return 1050; case 51: return 1051;
            case 52: return 1052; case 53: return 1053; case 54: return 1054; case 55: return 1055;
            case 56: return 1056; case 57: return 1057; case 58: return 1058; case 59: return 1059;
            case 60: return 1060; case 61: return 1061; case 62: return 1062; case 63: return 1063;
            case 64: return 1064; case 65: return 1065; case 66: return 1066; case 67: return 1067;
            case 68: return 1068; case 69: return 1069; case 70: return 1070; case 71: return 1071;
            case 72: return 1072; case 73: return 1073; case 74: return 1074; case 75: return 1075;
            case 76: return 1076; case 77: return 1077; case 78: return 1078; case 79: return 1079;
            case 80: return 1080; case 81: return 1081; case 82: return 1082; case 83: return 1083;
            case 84: return 1084; case 85: return 1085; case 86: return 1086; case 87: return 1087;
            case 88: return 1088; case 89: return 1089; case 90: return 1090; case 91: return 1091;
            case 92: return 1092; case 93: return 1093; case 94: return 1094; case 95: return 1095;
            case 96: return 1096; case 97: return 1097; case 98: return 1098; case 99: return 1099;
            case 100: return 1100; case 101: return 1101; case 102: return 1102; case 103: return 1103;
            case 104: return 1104; case 105: return 1105; case 106: return 1106; case 107: return 1107;
            case 108: return 1108; case 109: return 1109; case 110: return 1110; case 111: return 1111;
            case 112: return 1112; case 113: return 1113; case 114: return 1114; case 115: return 1115;
            case 116: return 1116; case 117: return 1117; case 118: return 1118; case 119: return 1119;
            case 120: return 1120; case 121: return 1121; case 122: return 1122; case 123: return 1123;
            case 124: return 1124; case 125: return 1125; case 126: return 1126; case 127: return 1127;
            case 128: return 1128; case 129: return 1129; case 130: return 1130; case 131: return 1131;
            case 132: return 1132; case 133: return 1133; case 134: return 1134; case 135: return 1135;
            case 136: return 1136; case 137: return 1137; case 138: return 1138; case 139: return 1139;
            case 140: return 1140; case 141: return 1141; case 142: return 1142; case 143: return 1143;
            case 144: return 1144; case 145: return 1145; case 146: return 1146; case 147: return 1147;
            case 148: return 1148; case 149: return 1149; case 150: return 1150; case 151: return 1151;
            case 152: return 1152; case 153: return 1153; case 154: return 1154; case 155: return 1155;
            case 156: return 1156; case 157: return 1157; case 158: return 1158; case 159: return 1159;
            case 160: return 1160; case 161: return 1161; case 162: return 1162; case 163: return 1163;
            case 164: return 1164; case 165: return 1165; case 166: return 1166; case 167: return 1167;
            case 168: return 1168; case 169: return 1169; case 170: return 1170; case 171: return 1171;
            case 172: return 1172; case 173: return 1173; case 174: return 1174; case 175: return 1175;
            case 176: return 1176; case 177: return 1177; case 178: return 1178; case 179: return 1179;
            case 180: return 1180; case 181: return 1181; case 182: return 1182; case 183: return 1183;
            case 184: return 1184; case 185: return 1185; case 186: return 1186; case 187: return 1187;
            case 188: return 1188; case 189: return 1189; case 190: return 1190; case 191: return 1191;
            case 192: return 1192; case 193: return 1193; case 194: return 1194; case 195: return 1195;
            case 196: return 1196; case 197: return 1197; case 198: return 1198; case 199: return 1199;
            case 200: return 1200; case 201: return 1201; case 202: return 1202; case 203: return 1203;
            case 204: return 1204; case 205: return 1205; case 206: return 1206; case 207: return 1207;
            case 208: return 1208; case 209: return 1209; case 210: return 1210; case 211: return 1211;
            case 212: return 1212; case 213: return 1213; case 214: return 1214; case 215: return 1215;
            case 216: return 1216; case 217: return 1217; case 218: return 1218; case 219: return 1219;
            case 220: return 1220; case 221: return 1221; case 222: return 1222; case 223: return 1223;
            case 224: return 1224; case 225: return 1225; case 226: return 1226; case 227: return 1227;
            case 228: return 1228; case 229: return 1229; case 230: return 1230; case 231: return 1231;
            case 232: return 1232; case 233: return 1233; case 234: return 1234; case 235: return 1235;
            case 236: return 1236; case 237: return 1237; case 238: return 1238; case 239: return 1239;
            case 240: return 1240; case 241: return 1241; case 242: return 1242; case 243: return 1243;
            case 244: return 1244; case 245: return 1245; case 246: return 1246; case 247: return 1247;
            case 248: return 1248; case 249: return 1249; case 250: return 1250; case 251: return 1251;
            case 252: return 1252; case 253: return 1253; case 254: return 1254; case 255: return 1255;
        }
        return -1;
    }

    /* a switch the compiler turns into a range check plus a SMALL table: the shape every other
     * program in the corpus has */
    static string Small(int n)
    {
        switch (n)
        {
            case 0: return "zero";
            case 1: return "one";
            case 2: return "two";
        }
        return "many";
    }

    static void Main()
    {
        Console.WriteLine(Table(0));
        Console.WriteLine(Table(128));
        Console.WriteLine(Table(255));
        Console.WriteLine(Small(1));
        Console.WriteLine(Small(9));

        /* every value agrees with the arithmetic the cases encode */
        int bad = 0;
        for (int i = 0; i < 256; i++)
            if (Table((byte)i) != 1000 + i) bad++;
        Console.WriteLine(bad);
    }
}
