# Platform name variables - used in makefiles everywhere
MSMSTEPPE := sm6150
TRINKET := trinket #SM6125

# UM families
UM_3_18_FAMILY := msm8996 msm8937 msm8953
UM_4_4_FAMILY := msm8998 sdm660
UM_4_9_FAMILY := sdm845 sdm710
UM_4_14_FAMILY := msmnile $(MSMSTEPPE) $(TRINKET) atoll
UM_4_19_FAMILY := kona lito bengal
UM_5_4_FAMILY := lahaina holi
UM_5_10_FAMILY := taro
UM_5_15_FAMILY := kalama crow
UM_6_1_FAMILY := pineapple volcano
UM_6_6_FAMILY := sun parrot
UM_6_12_FAMILY := canoe

ifeq ($(TARGET_KERNEL_VERSION),4.19)
# UM 4.9 upgraded to UM 4.19
UM_4_19_FAMILY := $(UM_4_19_FAMILY) $(UM_4_9_FAMILY)
UM_4_9_FAMILY :=
endif

ifeq ($(TARGET_KERNEL_VERSION),6.6)
# UM 5.10 upgraded to UM 6.6
UM_6_6_FAMILY := $(UM_6_6_FAMILY) $(UM_5_10_FAMILY)
UM_5_10_FAMILY :=
endif

ifeq ($(TARGET_KERNEL_VERSION),6.12)
# UM 5.4 upgraded to UM 6.12
UM_6_12_FAMILY := $(UM_6_12_FAMILY) $(UM_5_4_FAMILY)
UM_5_4_FAMILY :=
endif
