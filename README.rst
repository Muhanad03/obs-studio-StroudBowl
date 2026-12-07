StroudBowl OBS fork
==================

The Streams workspace opens with five bowling lanes. Add more streams as needed, each with its own scene, audio and YouTube RTMPS destination.

Download the `Windows x64 installer <https://github.com/Muhanad03/obs-studio-StroudBowl/releases/latest>`_. See the `StroudBowl setup and build guide <docs/stroudbowl.md>`_.

OBS Studio <https://obsproject.com>
The update is installed. StroudBowl can now retrieve and save each lane’s YouTube stream key when you pick its broadcast. **You set up Google access once for all five lanes.**

1. **Enable the API.** Open the [YouTube Data API v3 page](https://console.cloud.google.com/apis/library/youtube.googleapis.com). Select or create a project called **StroudBowl**, then click **Enable**.
2. **Set up sign-in.** Open [Google Auth Platform](https://console.cloud.google.com/auth/overview) in that same project. Click **Get started** if prompted. Enter **StroudBowl** as the app name and your email as the contact. For a regular Gmail account, choose **External**. Under **Audience → Test users**, add the Google account that manages the bowling channel. Under **Data Access**, add `https://www.googleapis.com/auth/youtube.force-ssl`. [Google’s consent setup guide](https://developers.google.com/workspace/guides/configure-oauth-consent)
3. **Download the client file.** Go to [Clients](https://console.cloud.google.com/auth/clients) → **Create client** → **Desktop app**. Name it **StroudBowl Windows**, click **Create**, and download the JSON file to the streaming PC. Keep it local. [Google’s desktop OAuth guide](https://developers.google.com/identity/protocols/oauth2/native-app)
4. **Connect the channel.** [Launch StroudBowl](C:/Users/mo/source/repos/Muhanad03/obs-studio-StroudBowl/build_stroudbowl/StroudBowl-portable/Launch-StroudBowl.cmd). On **Lane 1**, click **YouTube → Connect YouTube**, choose the JSON file, and sign in with the bowling channel’s account.
5. **Link each lane.** In [YouTube Studio](https://studio.youtube.com/), schedule one encoder broadcast per lane and assign each a distinct stream key. Back in StroudBowl, select **Lane 1’s broadcast → Use for this lane**. Repeat for lanes 2–5. The app saves the keys automatically. Linking leaves the streams stopped until you choose **Start**.

I tested key retrieval and duplicate-lane protection with simulated YouTube responses. Your first channel sign-in and lane link are the remaining live check.
