# This script requires create-dmg to be installed from https://github.com/sindresorhus/create-dmg
#
# Optional environment (all unset = upstream behaviour):
#   SIGNING_IDENTITY / SIGNING_PROVIDER_SHORTNAME  codesign identity (name or SHA-1) -> signed build
#   NOTARY_KEYCHAIN_PROFILE  notarytool keychain profile -> notarize + staple the DMG
#   NOTARY_KEYCHAIN          keychain holding that profile (default: the default keychain)
#   CODESIGN_ENTITLEMENTS    entitlements plist for the app's own signature
#   BUNDLE_ID_OVERRIDE       CFBundleIdentifier written into the built app before signing
#   BUNDLE_NAME_OVERRIDE     display/bundle name before signing; the bundle becomes "<name>.app"
#   DMG_BASENAME             output file name prefix (default Moonlight -> Moonlight-<version>.dmg)
BUILD_CONFIG=$1

fail()
{
	echo "$1" 1>&2
	exit 1
}

if [ "$BUILD_CONFIG" != "Debug" ] && [ "$BUILD_CONFIG" != "Release" ]; then
  fail "Invalid build configuration - expected 'Debug' or 'Release'"
fi

BUILD_ROOT=$PWD/build
SOURCE_ROOT=$PWD
BUILD_FOLDER=$BUILD_ROOT/build-$BUILD_CONFIG
INSTALLER_FOLDER=$BUILD_ROOT/installer-$BUILD_CONFIG

if [ -n "$CI_VERSION" ]; then
  VERSION=$CI_VERSION
else
  VERSION=`cat $SOURCE_ROOT/app/version.txt`
fi

if [ "$SIGNING_PROVIDER_SHORTNAME" == "" ]; then
  SIGNING_PROVIDER_SHORTNAME=$SIGNING_IDENTITY
fi
if [ "$SIGNING_IDENTITY" == "" ]; then
  SIGNING_IDENTITY=$SIGNING_PROVIDER_SHORTNAME
fi

[ "$SIGNING_IDENTITY" == "" ] || git diff-index --quiet HEAD -- || fail "Signed release builds must not have unstaged changes!"

echo Updating dependencies
python3 $SOURCE_ROOT/setup-deps.py

echo Cleaning output directories
rm -rf $BUILD_FOLDER
rm -rf $INSTALLER_FOLDER
mkdir $BUILD_ROOT
mkdir $BUILD_FOLDER
mkdir $INSTALLER_FOLDER

# Enable LTO for official builds
export CFLAGS=-flto=thin
export CXXFLAGS=-flto=thin
export LDFLAGS=-flto=thin

echo Configuring the project
pushd $BUILD_FOLDER
qmake $SOURCE_ROOT/moonlight-qt.pro QMAKE_APPLE_DEVICE_ARCHS="x86_64 arm64" || fail "Qmake failed!"
popd

echo Compiling Moonlight in $BUILD_CONFIG configuration
pushd $BUILD_FOLDER
make -j$(sysctl -n hw.logicalcpu) $(echo "$BUILD_CONFIG" | tr '[:upper:]' '[:lower:]') || fail "Make failed!"
popd

echo Saving dSYM file
pushd $BUILD_FOLDER
dsymutil app/Moonlight.app/Contents/MacOS/Moonlight -o Moonlight-$VERSION.dsym || fail "dSYM creation failed!"
cp -R Moonlight-$VERSION.dsym $INSTALLER_FOLDER || fail "dSYM copy failed!"
popd

echo Creating app bundle
EXTRA_ARGS=
if [ "$BUILD_CONFIG" == "Debug" ]; then EXTRA_ARGS="$EXTRA_ARGS -use-debug-libs"; fi
echo Extra deployment arguments: $EXTRA_ARGS
macdeployqt $BUILD_FOLDER/app/Moonlight.app $EXTRA_ARGS -qmldir=$SOURCE_ROOT/app/gui -appstore-compliant || fail "macdeployqt failed!"

echo Removing dSYM files from app bundle
find $BUILD_FOLDER/app/Moonlight.app/ -name '*.dSYM' | xargs rm -rf

APP_BUNDLE=$BUILD_FOLDER/app/Moonlight.app
if [ "$BUNDLE_ID_OVERRIDE" != "" ]; then
  echo Setting bundle identifier to $BUNDLE_ID_OVERRIDE
  plutil -replace CFBundleIdentifier -string "$BUNDLE_ID_OVERRIDE" "$APP_BUNDLE/Contents/Info.plist" || fail "Setting the bundle identifier failed!"
  plutil -replace CFBundleURLTypes.0.CFBundleURLName -string "$BUNDLE_ID_OVERRIDE.deeplink" "$APP_BUNDLE/Contents/Info.plist" || fail "Setting the URL type name failed!"
fi
if [ "$BUNDLE_NAME_OVERRIDE" != "" ]; then
  echo Setting bundle name to $BUNDLE_NAME_OVERRIDE
  plutil -replace CFBundleName -string "$BUNDLE_NAME_OVERRIDE" "$APP_BUNDLE/Contents/Info.plist" || fail "Setting the bundle name failed!"
  plutil -replace CFBundleDisplayName -string "$BUNDLE_NAME_OVERRIDE" "$APP_BUNDLE/Contents/Info.plist" || fail "Setting the display name failed!"
  mv "$APP_BUNDLE" "$BUILD_FOLDER/app/$BUNDLE_NAME_OVERRIDE.app" || fail "Renaming the app bundle failed!"
  APP_BUNDLE=$BUILD_FOLDER/app/$BUNDLE_NAME_OVERRIDE.app
fi

if [ "$SIGNING_IDENTITY" != "" ]; then
  echo Signing app bundle
  bash $SOURCE_ROOT/scripts/codesign-macos-app.sh "$APP_BUNDLE" "$SIGNING_IDENTITY" "$CODESIGN_ENTITLEMENTS" || fail "Signing failed!"
fi

echo Creating DMG
if [ "$SIGNING_IDENTITY" != "" ]; then
  create-dmg "$APP_BUNDLE" $INSTALLER_FOLDER --identity="$SIGNING_IDENTITY" --no-version-in-filename || fail "create-dmg failed!"
else
  create-dmg "$APP_BUNDLE" $INSTALLER_FOLDER --no-version-in-filename
  case $? in
    0) ;;
    2) ;;
    *) fail "create-dmg failed!";;
  esac
fi

# create-dmg names the image after the app's display name
DMG_FILE=$(find $INSTALLER_FOLDER -maxdepth 1 -name '*.dmg' | head -n 1)
[ "$DMG_FILE" != "" ] || fail "create-dmg produced no DMG!"

if [ "$NOTARY_KEYCHAIN_PROFILE" != "" ]; then
  NOTARY_KEYCHAIN_ARGS=()
  if [ "$NOTARY_KEYCHAIN" != "" ]; then NOTARY_KEYCHAIN_ARGS=(--keychain "$NOTARY_KEYCHAIN"); fi

  echo Uploading to App Notary service
  xcrun notarytool submit --keychain-profile "$NOTARY_KEYCHAIN_PROFILE" "${NOTARY_KEYCHAIN_ARGS[@]}" --wait "$DMG_FILE" || fail "Notary submission failed"

  echo Stapling notary ticket to DMG
  xcrun stapler staple -v "$DMG_FILE" || fail "Notary ticket stapling failed!"
fi

if [ "$DMG_BASENAME" == "" ]; then
  DMG_BASENAME=Moonlight
fi
mv "$DMG_FILE" "$INSTALLER_FOLDER/$DMG_BASENAME-$VERSION.dmg" || fail "Renaming the DMG failed!"
echo Build successful