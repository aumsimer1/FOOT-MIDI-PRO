#include <atomic>
#include <cmath>
#include <array>
#include <cstring>
#include <algorithm>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_extra/juce_gui_extra.h>
using namespace juce;
class EditorWindow : public DocumentWindow {
public:
 EditorWindow(AudioProcessorEditor* e):DocumentWindow("Plugin",Colours::black,DocumentWindow::closeButton){setUsingNativeTitleBar(true);setContentOwned(e,true);centreWithSize(getWidth(),getHeight());setVisible(true);}
 void closeButtonPressed() override {setVisible(false);}
};
// Audio callback wraps the existing player: input analysis before processing, mute after.
class LiveAudio : public AudioIODeviceCallback, public AudioPlayHead {
public:
 AudioProcessorPlayer& player;
 std::atomic<double> bpm{120.0}; std::atomic<bool> tuner{false};
 std::atomic<float> hz{0}; std::atomic<int> input{0};
 double rate=48000, ppq=0; int64 samples=0;
 std::array<float,1536> ring{}; int count=0, dec=0, stride=4;
 int hop=480;
 explicit LiveAudio(AudioProcessorPlayer& p):player(p){}
 Optional<PositionInfo> getPosition() const override {PositionInfo p;p.setBpm(bpm.load());p.setTimeInSamples(samples);p.setTimeInSeconds(samples/rate);p.setPpqPosition(ppq);p.setIsPlaying(true);p.setTimeSignature(TimeSignature{4,4});return p;}
 void audioDeviceAboutToStart(AudioIODevice* d) override {rate=d->getCurrentSampleRate();stride=jmax(1,roundToInt(rate/12000.0));hop=jlimit(1,1536,roundToInt(rate/stride*0.040));count=dec=0;samples=0;ppq=0;player.audioDeviceAboutToStart(d);}
 void audioDeviceStopped() override {player.audioDeviceStopped();hz=0;}
 void audioDeviceIOCallbackWithContext(const float* const* in,int ni,float* const* out,int no,int n,const AudioIODeviceCallbackContext& ctx) override {
  bool tuning=tuner.load();
  if(tuning){int ch=input.load();if(ch>=ni)ch=0;for(int i=0;i<n;++i){if(++dec<stride)continue;dec=0;ring[count++]=(ni>0&&in[ch])?in[ch][i]:0.0f;if(count==1536){analyse();std::memmove(ring.data(),ring.data()+hop,(1536-hop)*sizeof(float));count=1536-hop;}}}else{count=dec=0;hz=0;}
  player.audioDeviceIOCallbackWithContext(in,ni,out,no,n,ctx);
  if(tuning)for(int c=0;c<no;++c)if(out[c])FloatVectorOperations::clear(out[c],n);
  samples+=n;ppq+=n*bpm.load()/(60.0*rate);
 }
 void analyse(){double energy=0;for(float x:ring)energy+=x*x;if(energy/1536<0.000001){hz=0;return;}double sr=rate/stride;int lo=jmax(2,int(sr/1000)),hi=jmin(400,int(sr/55));std::array<float,401> corr{};for(int lag=lo;lag<=hi;++lag){double a=0,b=0,c=0;for(int i=0;i<768;++i){float x=ring[i],y=ring[i+lag];a+=x*y;b+=x*x;c+=y*y;}corr[lag]=float(a/std::sqrt(b*c+1e-20));}int best=0;for(int lag=lo+1;lag<hi;++lag)if(corr[lag]>0.82f&&corr[lag]>=corr[lag-1]&&corr[lag]>=corr[lag+1]){best=lag;break;}if(!best){hz=0;return;}float a=corr[best-1],b=corr[best],c=corr[best+1],den=a-2*b+c;float delta=std::abs(den)>1e-6f?0.5f*(a-c)/den:0;hz=float(sr/(best+jlimit(-0.5f,0.5f,delta)));}
};
class TunerPanel : public Component {
public:
 float hz=0;
 void paint(Graphics& g) override {
  g.fillAll(Colour(0xff101419)); auto w=float(getWidth()), h=float(getHeight());
  bool valid=std::isfinite(hz)&&hz>0; double n=valid?69+12*std::log2(hz/440.0):0; int k=roundToInt(n), c=roundToInt((n-k)*100);
  auto ink=valid?(std::abs(c)<=3?Colour(0xff43ed92):Colour(0xffff6464)):Colours::grey;
  g.setColour(Colours::white);g.setFont(18.0f);g.drawText("TUNER / MUTED",0,8,getWidth(),28,Justification::centred);
  float x=w/2,y=h*0.57f,r=jmin(w*0.40f,h*0.39f);
  for(int i=-10;i<=10;++i){float a=i*0.14f;g.setColour(i==0?Colour(0xff43ed92):Colours::grey);g.drawLine(x+r*std::sin(a),y-r*std::cos(a),x+(r- (i%5==0?14:7))*std::sin(a),y-(r-(i%5==0?14:7))*std::cos(a),2);}
  if(valid){float a=c*0.028f;g.setColour(ink);g.drawLine(x,y,x+(r-18)*std::sin(a),y-(r-18)*std::cos(a),3);}
  g.setColour(ink);g.setFont(48.0f);g.drawText(valid?MidiMessage::getMidiNoteName(k,true,false,4):"--",0,int(h*.59f),getWidth(),58,Justification::centred);
  g.setFont(17.0f);g.drawText(valid?String(c)+" CENT   /   "+String(hz,2)+" Hz":"Play one string",0,int(h*.82f),getWidth(),30,Justification::centred);
 }
};
class TunerWindow : public DocumentWindow {
public:
 TunerPanel* panel; std::function<void()> onClose;
 TunerWindow():DocumentWindow("FOOT LIVE PRO TUNER",Colours::black,closeButton){setUsingNativeTitleBar(true);panel=new TunerPanel;panel->setSize(420,300);setContentOwned(panel,true);centreWithSize(getWidth(),getHeight());setAlwaysOnTop(true);}
 void closeButtonPressed() override {if(onClose)onClose();}
};
class Main : public Component, private MidiInputCallback, private Timer {
 CriticalSection midiLock;
 StringArray pendingMidi, logLines;
 int pendingPC=-1;
 int activePC=-1, sentPC=-2, sentSnapshot=-2;
 String activeName;
 std::unique_ptr<MidiOutput> midiOut;
 AudioProcessorParameter* snapshotParam=nullptr;
 bool logDirty=false;
 std::atomic<bool> logging{false};
 ToggleButton logEnabled{"LIVE LOG"};
 double lastTick=0, lastSnapshotPoll=0;
 double worstGap=0, worstWork=0;
 int stallCount=0;
 Label guiStats;
 void setLabel(Label& l,const String& value){if(l.getText()!=value)l.setText(value,dontSendNotification);}
 double lastLogRefresh=0;
 void closeOutput(){tunerPacketValid=false;sentTuner=false;if(midiOut){midiOut->clearAllPendingMessages();midiOut->stopBackgroundThread();midiOut.reset();}}
 void queueMidi(const MidiMessage& m){if(midiOut){MidiBuffer b;b.addEvent(m,0);midiOut->sendBlockOfMessages(b,Time::getMillisecondCounterHiRes()+2.0,1000.0);}}
 void cacheSnapshot(){snapshotParam=nullptr;if(plugin)for(auto* p:plugin->getParameters())if(p->getName(128).equalsIgnoreCase("Snapshot Index")){snapshotParam=p;break;}}

 Array<MidiDeviceInfo> outputList;
 String outputId;
 ComboBox outputSelect;
 TextButton refreshOutputs{"REFRESH MIDI"}, testOutput{"TEST MIDI OUT"};
 void openOutput(){
  closeOutput();resetFeedback();
  int i=outputSelect.getSelectedId()-2;
  if(!isPositiveAndBelow(i,outputList.size())){outputId.clear();appendLog("MIDI OUT disabled");return;}
  outputId=outputList[i].identifier;
  midiOut=MidiOutput::openDevice(outputId);if(midiOut)midiOut->startBackgroundThread();
  appendLog(midiOut?"MIDI OUT opened: "+outputList[i].name:"MIDI OUT open failed: "+outputList[i].name);
  updateFeedback();
 }
 void refreshMidiOutputs(){
  closeOutput();resetFeedback();outputList=MidiOutput::getAvailableDevices();
  outputSelect.clear(dontSendNotification);outputSelect.addItem("No MIDI output",1);
  int selected=1;
  for(int i=0;i<outputList.size();++i){outputSelect.addItem(outputList[i].name,i+2);if(outputList[i].identifier==outputId)selected=i+2;}
  outputSelect.setSelectedId(selected,dontSendNotification);
  appendLog("MIDI OUT devices: "+String(outputList.size()));
  if(selected>1)openOutput();else if(outputId.isNotEmpty())appendLog("Saved MIDI OUT unavailable; refresh or select device");
 }
 void syncNow(){
  if(!midiOut){appendLog("MIDI OUT unavailable: select output first");return;}
  if(!plugin){appendLog("SYNC failed: no plugin loaded");return;}
  appendLog("SYNC MIDI requested");if(activePC<0)appendLog("No mapped PC selected");resetFeedback();updateFeedback();
 }
 TextButton syncFeedback{"SYNC MIDI"};
 Label snapshotStatus;
 void resetFeedback(){sentPC=-2;sentSnapshot=-2;sentTempo=-1;}
 void updateFeedback(){
  auto* out=midiOut.get();
  if(!plugin)return;
  int snapshot=-1;
  if(snapshotParam)snapshot=jlimit(0,7,roundToInt(snapshotParam->getValue()*7.0f));
  setLabel(snapshotStatus,snapshot>=0?"Snapshot "+String(snapshot+1):"Snapshot unavailable");
  if(!out)return;
  if(activePC>=0 && sentPC!=activePC){queueMidi(MidiMessage::programChange(1,activePC));sentPC=activePC;sentSnapshot=-2;appendLog("MIDI OUT PC "+String(activePC));
   uint8_t msg[36]={0x7d,0x46,0x4c,0x01,static_cast<uint8_t>(activePC)};
   int n=5; for(auto c:activeName){if(n>=36)break;msg[n++]=static_cast<uint8_t>(c>=32 && c<=126?c:'?');}
   queueMidi(MidiMessage::createSysExMessage(msg,n));appendLog("MIDI OUT NAME "+activeName);}
  if(snapshot>=0 && sentSnapshot!=snapshot){queueMidi(MidiMessage::controllerEvent(1,69,snapshot));sentSnapshot=snapshot;appendLog("MIDI OUT CC69 value="+String(snapshot));}
 }

 ComboBox presetSlot;
 TextEditor presetName;
 TextButton storePreset{"SAVE PRESET"}, recallPreset{"RECALL"};
 Label currentPreset;
 File presetFile(int pc) const {return config.getParentDirectory().getChildFile("Presets").getChildFile(String(pc)+".xml");}
 void selectSlot(int pc){presetSlot.setSelectedId(pc+1,dontSendNotification);auto x=XmlDocument::parse(presetFile(pc));presetName.setText(x?x->getStringAttribute("name"):String(),false);}
 void storeSlot(){if(!plugin)return;int pc=presetSlot.getSelectedId()-1;if(pc<0)return;auto name=presetName.getText().trim();if(name.isEmpty())name="Preset "+String(pc);MemoryBlock data;plugin->getStateInformation(data);if(data.getSize()==0){appendLog("Empty plugin state");return;}XmlElement x("PRESET");x.setAttribute("name",name);x.setAttribute("plugin",pluginPath);x.setAttribute("state",data.toBase64Encoding());auto f=presetFile(pc);if(f.getParentDirectory().createDirectory().wasOk()&&x.writeTo(f)){activePC=pc;activeName=name;resetFeedback();currentPreset.setText("PC "+String(pc)+" - "+name,dontSendNotification);appendLog("Saved PC "+String(pc)+" - "+name);}else appendLog("Preset save failed");}
 void recallSlot(int pc){if(!plugin)return;auto x=XmlDocument::parse(presetFile(pc));if(!x||!x->hasTagName("PRESET")){appendLog("PC "+String(pc)+" not saved");return;}if(x->getStringAttribute("plugin")!=pluginPath){appendLog("Preset belongs to another plugin");return;}MemoryBlock data;if(!data.fromBase64Encoding(x->getStringAttribute("state"))||data.getSize()==0){appendLog("Invalid preset state");return;}player.setProcessor(nullptr);plugin->setStateInformation(data.getData(),(int)data.getSize());player.setProcessor(plugin.get());plugin->setPlayHead(&live);selectSlot(pc);activePC=pc;activeName=x->getStringAttribute("name");resetFeedback();currentPreset.setText("PC "+String(pc)+" - "+x->getStringAttribute("name"),dontSendNotification);appendLog("Recalled PC "+String(pc));}

 String lastProgram;
 TextEditor diagnostic;
 TextButton inspect{"DIAGNOSTIC"}, exportLog{"EXPORT LOG"}, clearLog{"CLEAR"}, exportState{"EXPORT STATE"};
 std::unique_ptr<FileChooser> stateChooser;
 void exportPluginState(){if(!plugin){appendLog("No plugin loaded");return;} MemoryBlock data;plugin->getStateInformation(data);if(data.getSize()==0){appendLog("Empty plugin state");return;} stateChooser=std::make_unique<FileChooser>("Export plugin state",File::getSpecialLocation(File::userDocumentsDirectory).getChildFile("HELIX_STATE.bin"),"*.bin");stateChooser->launchAsync(FileBrowserComponent::saveMode|FileBrowserComponent::canSelectFiles|FileBrowserComponent::warnAboutOverwriting,[safe=Component::SafePointer<Main>(this),data](const FileChooser& f){if(safe!=nullptr&&f.getResult()!=File{}){bool ok=f.getResult().replaceWithData(data.getData(),data.getSize());safe->appendLog(ok?"STATE EXPORTED: "+String((int64)data.getSize())+" bytes":"STATE EXPORT FAILED");}});}
 std::unique_ptr<FileChooser> logChooser;
 void handleIncomingMidiMessage(MidiInput*, const MidiMessage& m) override {
  String line;
  const bool capture=logging.load();
  if(m.isProgramChange()) line="PC "+String(m.getProgramChangeNumber());
  else if(m.isController()) line="CC "+String(m.getControllerNumber())+" value="+String(m.getControllerValue());
  else return;
  const ScopedLock lock(midiLock); if(m.isController()&&m.getChannel()==1&&m.getControllerValue()>0){if(m.getControllerNumber()==64)tapAt(Time::getMillisecondCounterHiRes());} if(m.isController()&&m.getChannel()==1&&m.getControllerNumber()==80&&tunerEvents.size()<32)tunerEvents.add(m.getControllerValue()>0?1:0); if(m.isProgramChange()&&m.getChannel()==1)pendingPC=m.getProgramChangeNumber(); if(capture && pendingMidi.size()<256) pendingMidi.add("MIDI ch="+String(m.getChannel())+" "+line);
 }
 void appendLog(const String& line){if(!logging.load())return;StringArray lines;lines.addLines(line);for(auto& l:lines)logLines.add(l.substring(0,2048));while(logLines.size()>500)logLines.remove(0);logDirty=true;}
 void refreshLog(double now){if(!logDirty||now-lastLogRefresh<1000)return;lastLogRefresh=now;logDirty=false;diagnostic.setText(logLines.joinIntoString("\n"),false);diagnostic.moveCaretToEnd();}
 void timerCallback() override {
  const double start=Time::getMillisecondCounterHiRes();
  Array<int> events;
  {const ScopedLock lock(midiLock);events.swapWith(tunerEvents);}
  for(auto e:events){if(e==1||live.tuner.load())toggleTuner();}
  sendTunerFeedback();
  if(lastTick>0 && start-lastTick<45)return;
  if(lastTick>0){double gap=start-lastTick;worstGap=jmax(worstGap,gap);if(gap>150)++stallCount;}
  lastTick=start;
  StringArray batch;int pc=-1;
  {const ScopedLock lock(midiLock);batch.swapWith(pendingMidi);pc=pendingPC;pendingPC=-1;}
  updateTempo();updateTunerGraphic();
  if(pc>=0 && pc!=activePC){recallSlot(pc);lastSnapshotPoll=0;}
  if(!batch.isEmpty())appendLog(batch.joinIntoString("\n"));
  if(start-lastSnapshotPoll>=100){lastSnapshotPoll=start;updateFeedback();}
  refreshLog(start);
  worstWork=jmax(worstWork,Time::getMillisecondCounterHiRes()-start);
  setLabel(guiStats,"GUI stalls >150 ms: "+String(stallCount)+" | Max gap: "+String(worstGap,0)+" ms | Timer: "+String(worstWork,0)+" ms");
 }
 void inspectPlugin(){logging=true;logEnabled.setToggleState(true,dontSendNotification);if(!plugin){appendLog("No plugin loaded");return;}StringArray lines;lines.add("PLUGIN: "+plugin->getName());lines.add("PROGRAM COUNT: "+String(plugin->getNumPrograms()));for(int i=0;i<jmin(256,plugin->getNumPrograms());++i)lines.add("PROGRAM "+String(i)+": "+plugin->getProgramName(i));for(auto* p:plugin->getParameters())lines.add("PARAM "+String(p->getParameterIndex())+" "+p->getName(128)+" = "+p->getCurrentValueAsText()+" normalized="+String(p->getValue(),5));MemoryBlock state;plugin->getStateInformation(state);lines.add("STATE SIZE: "+String((int64)state.getSize())+" bytes");appendLog(lines.joinIntoString("\n"));}
 void exportDiagnostic(){logChooser=std::make_unique<FileChooser>("Export diagnostic log",File::getSpecialLocation(File::userDocumentsDirectory).getChildFile("FOOT_LIVE_DIAGNOSTIC.txt"),"*.txt");logChooser->launchAsync(FileBrowserComponent::saveMode|FileBrowserComponent::canSelectFiles|FileBrowserComponent::warnAboutOverwriting,[safe=Component::SafePointer<Main>(this)](const FileChooser& f){if(safe!=nullptr&&f.getResult()!=File{}){auto ok=f.getResult().replaceWithText(safe->guiStats.getText()+"\n"+safe->logLines.joinIntoString("\n"));safe->status.setText(ok?"Log exported":"Export failed",dontSendNotification);}});}

 AudioDeviceManager devices;
 AudioProcessorPlayer player;
 LiveAudio live{player};
 TextButton tapButton{"TAP"}, tunerButton{"TUNER"}; Label tempoLabel,tunerLabel; ComboBox tunerInput;
 Array<double> taps; Array<int> tunerEvents; double lastTapTime=0; int sentTempo=-1;
 std::unique_ptr<TunerWindow> tunerWindow; double lastTunerSend=0; bool sentTuner=false; bool tunerPacketValid=false; std::array<uint8,9> lastTunerPacket{};
 void updateTunerGraphic(){float f=live.hz.load();if(live.tuner.load() && tunerWindow && tunerWindow->panel->hz!=f){tunerWindow->panel->hz=f;tunerWindow->panel->repaint();}}
 void sendTunerFeedback(){bool on=live.tuner.load();float f=live.hz.load();double now=Time::getMillisecondCounterHiRes();if(!midiOut)return;if(!on&&!sentTuner&&tunerPacketValid)return;if(on&&sentTuner&&now-lastTunerSend<20)return;bool valid=on&&std::isfinite(f)&&f>0;double n=valid?69+12*std::log2(f/440.0):0;int k=roundToInt(n);int c=jlimit(-50,50,roundToInt((n-k)*100));int freq=jlimit(0,16383,roundToInt(valid?f*10:0));uint8 msg[]={0x7d,0x46,0x4c,2,uint8(on),uint8(valid?jlimit(0,127,k):127),uint8(c+50),uint8(freq>>7),uint8(freq&127)};std::array<uint8,9> packet{};std::copy_n(msg,9,packet.begin());if(tunerPacketValid&&packet==lastTunerPacket&&now-lastTunerSend<250)return;queueMidi(MidiMessage::createSysExMessage(msg,sizeof(msg)));lastTunerPacket=packet;tunerPacketValid=true;sentTuner=on;lastTunerSend=now;}
 void tapAt(double now){if(lastTapTime>0){double dt=now-lastTapTime;if(dt>=200 && dt<=2000){taps.add(dt);while(taps.size()>4)taps.remove(0);double sum=0;for(auto v:taps)sum+=v;live.bpm=60000.0*taps.size()/sum;}else taps.clear();}lastTapTime=now;}
 void toggleTuner(){live.hz=0;live.tuner=!live.tuner.load();sendTunerFeedback();if(live.tuner.load()){if(!tunerWindow){tunerWindow=std::make_unique<TunerWindow>();tunerWindow->onClose=[this]{if(live.tuner.load())toggleTuner();};}tunerWindow->setVisible(true);tunerWindow->toFront(true);}else if(tunerWindow)tunerWindow->setVisible(false);updateTunerGraphic();tunerButton.setToggleState(live.tuner.load(),dontSendNotification);appendLog(live.tuner.load()?"TUNER ON / MUTED":"TUNER OFF");}
 void updateTempo(){int raw=roundToInt((live.bpm.load()-30)*16383/270);setLabel(tempoLabel,String(live.bpm.load(),1)+" BPM");if(midiOut&&raw!=sentTempo){queueMidi(MidiMessage::controllerEvent(16,20,raw>>7));queueMidi(MidiMessage::controllerEvent(16,52,raw&127));sentTempo=raw;appendLog("MIDI OUT BPM "+String(live.bpm.load(),1));}if(!live.tuner.load()){setLabel(tunerLabel,"Tuner off");return;}float f=live.hz.load();if(f<=0){setLabel(tunerLabel,"MUTED / Play one string");return;}double note=69+12*std::log2(f/440.0);int k=roundToInt(note);setLabel(tunerLabel,"MUTED / "+MidiMessage::getMidiNoteName(k,true,true,4)+"  "+String(roundToInt((note-k)*100))+" cents");}
 AudioPluginFormatManager formats;
 std::unique_ptr<AudioPluginInstance> plugin;
 std::unique_ptr<EditorWindow> editor;
 std::unique_ptr<FileChooser> chooser;
 TextButton load{"LOAD VST3"}, show{"OPEN PLUGIN"}, settings{"AUDIO / MIDI"}, save{"SAVE"};
 Label title, status;
 File config = File::getSpecialLocation(File::userApplicationDataDirectory).getChildFile("FOOT LIVE PRO").getChildFile("session.xml");
 String pluginPath;
public:
 Main(){
  setSize(780,700);title.setText("FOOT LIVE PRO / V12 TUNER FAST RESPONSE",dontSendNotification);title.setFont(Font(26.0f));status.setText("Select audio interface, then load VST3",dontSendNotification);
  for(auto* c:std::initializer_list<Component*>{&title,&status,&guiStats,&logEnabled,&load,&show,&settings,&save,&inspect,&exportLog,&clearLog,&exportState,&diagnostic,&presetSlot,&presetName,&storePreset,&recallPreset,&currentPreset,&snapshotStatus,&syncFeedback,&outputSelect,&refreshOutputs,&testOutput,&tapButton,&tunerButton,&tempoLabel,&tunerLabel,&tunerInput})addAndMakeVisible(c);
  for(int i=0;i<128;++i)presetSlot.addItem("PC "+String(i),i+1);selectSlot(0);presetSlot.onChange=[this]{selectSlot(presetSlot.getSelectedId()-1);};presetName.setTextToShowWhenEmpty("Preset name",Colours::grey);storePreset.onClick=[this]{storeSlot();};recallPreset.onClick=[this]{recallSlot(presetSlot.getSelectedId()-1);};currentPreset.setText("No mapped preset selected",dontSendNotification);logEnabled.onClick=[this]{logging=logEnabled.getToggleState();};diagnostic.setMultiLine(true);diagnostic.setReadOnly(true);diagnostic.setScrollbarsShown(true);inspect.onClick=[this]{inspectPlugin();};exportLog.onClick=[this]{exportDiagnostic();};exportState.onClick=[this]{exportPluginState();};clearLog.onClick=[this]{logLines.clear();logDirty=false;diagnostic.clear();};show.setEnabled(false);formats.addDefaultFormats();
  tapButton.onClick=[this]{const ScopedLock lock(midiLock);tapAt(Time::getMillisecondCounterHiRes());};tunerButton.onClick=[this]{toggleTuner();};tunerInput.addItem("Input 1",1);tunerInput.addItem("Input 2",2);tunerInput.setSelectedId(2);live.input=1;tunerInput.onChange=[this]{live.input=tunerInput.getSelectedId()-1;};
  auto saved=XmlDocument::parse(config);
  if(saved)live.bpm=jlimit(30.0,300.0,saved->getDoubleAttribute("bpm",120));
  if(saved)outputId=saved->getStringAttribute("midiOutputId");
  outputSelect.onChange=[this]{openOutput();};
  refreshOutputs.onClick=[this]{refreshMidiOutputs();};
  testOutput.onClick=[this]{syncNow();};
  refreshMidiOutputs();
  auto err=devices.initialise(2,2,saved?saved->getChildByName("DEVICESETUP"):nullptr,true);
  if(err.isNotEmpty())status.setText(err,dontSendNotification);
  devices.addAudioCallback(&live);devices.addMidiInputDeviceCallback({},&player);devices.addMidiInputDeviceCallback({},this);startTimer(25);syncFeedback.onClick=[this]{syncNow();};
  load.onClick=[this]{choose();};show.onClick=[this]{openEditor();};save.onClick=[this]{saveSession(true);};
  settings.onClick=[this]{DialogWindow::LaunchOptions o;o.content.setOwned(new AudioDeviceSelectorComponent(devices,0,2,1,2,true,false,true,false));o.content->setSize(520,500);o.dialogTitle="Audio and MIDI settings";o.dialogBackgroundColour=Colour(0xff20252e);o.escapeKeyTriggersCloseButton=true;o.useNativeTitleBar=true;o.resizable=true;o.launchAsync();};
  if(saved && saved->getStringAttribute("plugin").isNotEmpty()){
   auto path=saved->getStringAttribute("plugin"); auto state=saved->getStringAttribute("state");
   MessageManager::callAsync([safe=Component::SafePointer<Main>(this),path,state,pc=saved->getIntAttribute("activePC",-1),name=saved->getStringAttribute("activeName")]{if(safe!=nullptr){MemoryBlock data;data.fromBase64Encoding(state);safe->loadPlugin(File(path),&data);if(safe->plugin && safe->pluginPath==path && pc>=0 && pc<128){safe->activePC=pc;safe->activeName=name;safe->selectSlot(pc);safe->currentPreset.setText("PC "+String(pc)+" - "+name,dontSendNotification);safe->resetFeedback();}}});
  }
 }
 ~Main() override {stopTimer();live.tuner=false;sendTunerFeedback();closeOutput();tunerWindow.reset();devices.removeMidiInputDeviceCallback({},this);saveSession(false);devices.removeMidiInputDeviceCallback({},&player);devices.removeAudioCallback(&live);player.setProcessor(nullptr);editor.reset();plugin.reset();}
 void saveSession(bool report){
  auto root=XmlDocument::parse(config);if(!root||!root->hasTagName("FOOTLIVE"))root=std::make_unique<XmlElement>("FOOTLIVE");
  root->setAttribute("midiOutputId",outputId);root->setAttribute("bpm",live.bpm.load());
  if(auto audio=devices.createStateXml()){if(auto* old=root->getChildByName("DEVICESETUP"))root->removeChildElement(old,true);root->addChildElement(audio.release());}
  if(plugin){MemoryBlock state;plugin->getStateInformation(state);root->setAttribute("activePC",activePC);root->setAttribute("activeName",activeName);root->setAttribute("plugin",pluginPath);root->setAttribute("state",state.toBase64Encoding());}
  auto dir=config.getParentDirectory();bool ok=dir.createDirectory().wasOk()&&root->writeTo(config);
  if(report)status.setText(ok?"Session saved":"Could not save session",dontSendNotification);
 }
 void paint(Graphics& g) override {g.fillAll(Colour(0xff151920));}
 void resized() override {auto r=getLocalBounds().reduced(24);title.setBounds(r.removeFromTop(55));status.setBounds(r.removeFromTop(60));auto row=r.removeFromTop(48);load.setBounds(row.removeFromLeft(170).reduced(3));show.setBounds(row.removeFromLeft(170).reduced(3));settings.setBounds(row.removeFromLeft(190).reduced(3));save.setBounds(row.reduced(3));auto stateRow=r.removeFromTop(32);currentPreset.setBounds(stateRow.removeFromLeft(340));syncFeedback.setBounds(stateRow.removeFromRight(120).reduced(2));snapshotStatus.setBounds(stateRow);auto midiRow=r.removeFromTop(42);testOutput.setBounds(midiRow.removeFromRight(150).reduced(3));refreshOutputs.setBounds(midiRow.removeFromRight(150).reduced(3));outputSelect.setBounds(midiRow.reduced(3));auto presets=r.removeFromTop(42);presetSlot.setBounds(presets.removeFromLeft(100).reduced(3));presetName.setBounds(presets.removeFromLeft(260).reduced(3));storePreset.setBounds(presets.removeFromLeft(180).reduced(3));recallPreset.setBounds(presets.reduced(3));auto tr=r.removeFromTop(42);tapButton.setBounds(tr.removeFromLeft(80).reduced(3));tempoLabel.setBounds(tr.removeFromLeft(110));tunerButton.setBounds(tr.removeFromLeft(90).reduced(3));tunerInput.setBounds(tr.removeFromLeft(100).reduced(3));tunerLabel.setBounds(tr);auto tools=r.removeFromTop(42);inspect.setBounds(tools.removeFromLeft(180).reduced(3));exportLog.setBounds(tools.removeFromLeft(180).reduced(3));clearLog.setBounds(tools.removeFromLeft(100).reduced(3));exportState.setBounds(tools.removeFromLeft(180).reduced(3));auto metrics=r.removeFromTop(28);logEnabled.setBounds(metrics.removeFromRight(110));guiStats.setBounds(metrics);diagnostic.setBounds(r.reduced(3));}
 void choose(){chooser=std::make_unique<FileChooser>("Select VST3",File("C:/Program Files/Common Files/VST3"),"*.vst3");chooser->launchAsync(FileBrowserComponent::openMode|FileBrowserComponent::canSelectFiles|FileBrowserComponent::canSelectDirectories,[safe=Component::SafePointer<Main>(this)](const FileChooser& f){if(safe!=nullptr&&f.getResult().exists())safe->loadPlugin(f.getResult());});}
 void loadPlugin(File f,const MemoryBlock* state=nullptr){
  OwnedArray<PluginDescription> found;for(auto* fmt:formats.getFormats())if(fmt->fileMightContainThisPluginType(f.getFullPathName()))fmt->findAllTypesForFile(found,f.getFullPathName());
  if(found.isEmpty()){status.setText("No VST3 found - select plugin again",dontSendNotification);return;}
  auto* d=devices.getCurrentAudioDevice();String error;auto p=formats.createPluginInstance(*found[0],d?d->getCurrentSampleRate():48000.0,d?d->getCurrentBufferSizeSamples():256,error);
  if(!p){status.setText(error,dontSendNotification);return;}
  if(state&&state->getSize()>0)p->setStateInformation(state->getData(),(int)state->getSize());
  player.setProcessor(nullptr);editor.reset();snapshotParam=nullptr;plugin=std::move(p);cacheSnapshot();pluginPath=f.getFullPathName();player.setProcessor(plugin.get());plugin->setPlayHead(&live);status.setText("Loaded: "+plugin->getName(),dontSendNotification);show.setEnabled(true);activePC=-1;activeName.clear();resetFeedback();currentPreset.setText("No mapped preset selected",dontSendNotification);lastProgram.clear();appendLog("Loaded: "+plugin->getName());openEditor();saveSession(false);
 }
 void openEditor(){if(!plugin)return;if(!editor){if(auto* e=plugin->createEditorIfNeeded())editor=std::make_unique<EditorWindow>(e);}if(editor){editor->setVisible(true);editor->toFront(true);}}
};
class App:public JUCEApplication {std::unique_ptr<DocumentWindow> w;public:const String getApplicationName() override{return "FOOT LIVE PRO";}const String getApplicationVersion() override{return "0.11.0";}void initialise(const String&) override{struct W:DocumentWindow{W():DocumentWindow("FOOT LIVE PRO",Colours::black,allButtons){setUsingNativeTitleBar(true);setContentOwned(new Main,true);centreWithSize(getWidth(),getHeight());setVisible(true);}void closeButtonPressed()override{JUCEApplication::getInstance()->systemRequestedQuit();}};w=std::make_unique<W>();}void shutdown()override{w.reset();}};
START_JUCE_APPLICATION(App)
