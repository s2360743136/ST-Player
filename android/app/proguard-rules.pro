# kotlinx.serialization：@Serializable 的类靠生成的 serializer() 解析 JSON，混淆时要留着
-keepattributes *Annotation*, InnerClasses
-keepclassmembers class com.stplayer.android.** {
    *** Companion;
}
-keepclasseswithmembers class com.stplayer.android.** {
    kotlinx.serialization.KSerializer serializer(...);
}
