#include <QtTest>

#include "streaming/input/controllermodel.h"

using namespace ControllerModel;

class TestControllerModel : public QObject
{
    Q_OBJECT

private slots:
    void wireValuesMatchSunshine()
    {
        // platf::gamepad_model_t in SunshineStream/Sunshine src/platform/common.h
        QCOMPARE(LI_CMODEL_UNSPECIFIED, 0);
        QCOMPARE(LI_CMODEL_XBOX_360, 1);
        QCOMPARE(LI_CMODEL_XBOX_ONE, 2);
        QCOMPARE(LI_CMODEL_XBOX_SERIES, 3);
        QCOMPARE(LI_CMODEL_DUALSHOCK4, 4);
        QCOMPARE(LI_CMODEL_DUALSENSE, 5);
        QCOMPARE(LI_CMODEL_SWITCH_PRO, 6);
    }

    void models()
    {
        QCOMPARE((int)arrivalType(LI_CTYPE_XBOX, PadKind::Xbox360, 0x045e, 0x028e, false), 0x11);
        QCOMPARE((int)arrivalType(LI_CTYPE_XBOX, PadKind::XboxOne, 0x045e, 0x02ea, false), 0x21);
        QCOMPARE((int)arrivalType(LI_CTYPE_XBOX, PadKind::XboxOne, 0x045e, 0x0b12, false), 0x31);
        QCOMPARE((int)arrivalType(LI_CTYPE_XBOX, PadKind::XboxOne, 0x045e, 0x0b13, false), 0x31);
        QCOMPARE((int)arrivalType(LI_CTYPE_XBOX, PadKind::XboxOne, 0x20d6, 0x2009, true), 0x31);
        QCOMPARE((int)arrivalType(LI_CTYPE_PS, PadKind::PS4, 0x054c, 0x09cc, false), 0x42);
        QCOMPARE((int)arrivalType(LI_CTYPE_PS, PadKind::PS5, 0x054c, 0x0ce6, true), 0x52);
        QCOMPARE((int)arrivalType(LI_CTYPE_NINTENDO, PadKind::SwitchPro, 0x057e, 0x2009, true), 0x63);
    }

    void unknownModelIsPlainFamily()
    {
        QCOMPARE((int)arrivalType(LI_CTYPE_PS, PadKind::Other, 0x054c, 0x0268, false), (int)LI_CTYPE_PS);        // PS3
        QCOMPARE((int)arrivalType(LI_CTYPE_NINTENDO, PadKind::Other, 0x057e, 0x2006, false), (int)LI_CTYPE_NINTENDO); // Joy-Con
        QCOMPARE((int)arrivalType(LI_CTYPE_STEAM, PadKind::Other, 0x28de, 0x1205, false), (int)LI_CTYPE_STEAM);
        QCOMPARE((int)arrivalType(LI_CTYPE_UNKNOWN, PadKind::Other, 0, 0, true), (int)LI_CTYPE_UNKNOWN);
    }

    void familyMismatchSendsNoModel()
    {
        // Sunshine matches a model only together with its family; never send a contradictory pair.
        QCOMPARE((int)arrivalType(LI_CTYPE_STEAM, PadKind::XboxOne, 0x28de, 0x1205, false), (int)LI_CTYPE_STEAM);
        QCOMPARE((int)arrivalType(LI_CTYPE_UNKNOWN, PadKind::PS5, 0, 0, false), (int)LI_CTYPE_UNKNOWN);
    }
};

QTEST_GUILESS_MAIN(TestControllerModel)
#include "tst_controllermodel.moc"
